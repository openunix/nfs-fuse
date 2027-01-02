/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/mount.h>
#include <mntent.h>
#include <pwd.h>
#include <libgen.h>
#include <getopt.h>
#include <errno.h>
#include <fuse_opt.h>

#include "log.h"
#include "hsfs.h"
#include "hsx_fuse.h"
#include "xcommon.h"
#include "nls.h"
#include "utils/mount/parse_dev.h"
#include "mount_constants.h"

int __INIT_DEBUG = 0;

char *progname = NULL;
int verbose = 0;
int nomtab = 0;
int fg = 0;

static void exit_usage(int err)
{
	printf(
"usage: %s remotetarget dir [-rvVwfnh] [-o nfsoptions]\n",
	program_invocation_short_name);
	if (err)
		exit(EX_USAGE);

	printf("options:\n\t-r\t\tMount file system readonly\n");
	printf("\t-v\t\tVerbose\n");
	printf("\t-w\t\tMount file system read-write\n");
	printf("\t-n\t\tDo not update /etc/mtab\n");

	fuse_cmdline_help();
	fuse_lowlevel_help();
	printf("    -o nfsoptions\t   Refer mount.nfs-fuse(8) or nfs-fuse(5)\n\n");
	exit(0);
}

static void print_version(void)
{
	printf("%s: (%s)\n", program_invocation_short_name, PACKAGE_STRING);
	printf("Copyright (C) 2012-2026 Feng Shuo and the HSFS / nfs-fuse contributors.\n"
	       "License GPLv3+: GNU GPL version 3 or later <https://gnu.org/licenses/gpl.html>.\n"
	       "This is free software: you are free to change and redistribute it.\n"
	       "There is NO WARRANTY, to the extent permitted by law.\n\n");
	printf("FUSE library version %s\n", fuse_pkgversion());
	fuse_lowlevel_version();
	exit(0);
}

static struct fuse_lowlevel_ops hsfs_oper = {
	.init = hsx_fuse_init,
	.getattr = hsx_fuse_getattr,
	.statfs = hsx_fuse_statfs,
	.lookup = hsx_fuse_lookup,
	.mkdir = hsx_fuse_mkdir,
	.open = hsx_fuse_open,
	.release = hsx_fuse_release,
	.fsync = hsx_fuse_fsync,
	.flush = hsx_fuse_flush,
	.read = hsx_fuse_read,
	.write = hsx_fuse_write,
	.setattr = hsx_fuse_setattr,
	.forget = hsx_fuse_forget,
	.rmdir = hsx_fuse_rmdir,
	.unlink = hsx_fuse_unlink,
	.readlink = hsx_fuse_readlink,
	.symlink = hsx_fuse_symlink,
	.rename = hsx_fuse_rename,
	.readdir = hsx_fuse_readdir,
	.opendir = hsx_fuse_opendir,
	.releasedir = hsx_fuse_releasedir,
	.mknod = hsx_fuse_mknod,
	.link = hsx_fuse_link,
	.create = hsx_fuse_create,
	.access = hsx_fuse_access,
	.getxattr = hsx_fuse_getxattr,
	.setxattr = hsx_fuse_setxattr,
	.readdirplus = hsx_fuse_readdir_plus,
};

/*
 * libfuse3 no longer exports fuse_lowlevel_is_lib_option(), so keep our own
 * list of the options handled by libfuse itself (fuse_lowlevel.c/fuse.c).
 */
static int hsi_is_fuse_lib_option(const char *opt)
{
	static const char *const lib_opts[] = {
		/* low level */
		"allow_other", "allow_root", "auto_unmount", "max_write",
		"max_readahead", "max_background", "congestion_threshold",
		"async_read", "sync_read", "atomic_o_trunc", "no_remote_lock",
		"no_remote_flock", "no_remote_posix_lock", "splice_write",
		"splice_move", "splice_read", "default_permissions",
		"io_uring_q_depth", "clone_fd", "max_idle_threads",
		/* high level */
		"debug", "hard_remove", "use_ino", "readdir_ino", "direct_io",
		"kernel_cache", "auto_cache", "noauto_cache", "umask",
		"uid", "gid", "entry_timeout", "attr_timeout",
		"ac_attr_timeout", "negative_timeout", "noforget", "remember",
		"nopath", "intr", "intr_signal", "modules", "writeback_cache",
		"no_rofd_flush", "parallel_direct_writes", "cache",
		NULL
	};
	size_t n;
	int i;

	for (i = 0; lib_opts[i]; i++) {
		n = strlen(lib_opts[i]);
		if (!strncmp(opt, lib_opts[i], n) &&
		    (opt[n] == '\0' || opt[n] == '='))
			return 1;
	}
	return 0;
}

#define HSFS_CMD_OPT(t, p) \
	{ t, offsetof(struct hsfs_cmdline_opts, p), 1 }
static const struct fuse_opt hsfs_cmdline_spec[] = {
	/* CMD options, -r, -V, -w, -f, -h will be handled by fuse,
	while -f has a different meaning in fuse, add it back later. */
	HSFS_CMD_OPT("--fake", fake),
	HSFS_CMD_OPT("-f", fake),
	HSFS_CMD_OPT("debug=%x", debug),
	HSFS_CMD_OPT("nfsvers=%d", nfsvers),
	HSFS_CMD_OPT("vers=%d", nfsvers),

	/* options mount(8) passes to a mount helper */
	FUSE_OPT_KEY("-n", 'n'),
	FUSE_OPT_KEY("-s", 's'),
	FUSE_OPT_KEY("-v", 'v'),

	FUSE_OPT_END
};

/*
 * Options that only mean something to mount(8) or the mount.nfs family.
 * They are accepted and dropped, as libfuse would reject them.
 */
static int hsfs_is_mount8_option(const char *opt)
{
	static const char *const names[] = {
		"defaults", "auto", "noauto", "user", "users", "nouser",
		"owner", "group", "_netdev", "nofail", "diratime",
		"nodiratime", "relatime", "norelatime", "strictatime",
		"nostrictatime", "lazytime", "nolazytime", "comment",
		"x-systemd", "x-mount", "loop", "bg", "fg", "sloppy",
		NULL
	};
	size_t n;
	int i;

	for (i = 0; names[i]; i++) {
		n = strlen(names[i]);
		if (!strncmp(opt, names[i], n) &&
		    (opt[n] == '\0' || opt[n] == '=' || opt[n] == '.'))
			return 1;
	}
	return 0;
}

/*
 * The options of nfs(5) that the NFS mount code reads (lib/hsfs_nfs.c for
 * NFSv4, nfs3/hsfs_nfs3.c for NFSv3).  They go there and not to libfuse,
 * which would reject them; what is not in this list (ro, noatime, ...) is
 * libfuse's, which knows those or rejects them.
 */
static int hsfs_is_nfs_option(const char *opt)
{
	static const char *const valued[] = {
		"rsize", "wsize", "timeo", "retrans", "acregmin", "acregmax",
		"acdirmin", "acdirmax", "actimeo", "port", "mountport",
		"mountprog", "mountvers", "mounthost", "nfsprog", "namlen",
		"addr", "proto", "sec", "context",
		NULL
	};
	/* with an optional "no" in front of them */
	static const char *const flags[] = {
		"soft", "hard", "intr", "posix", "cto", "ac", "tcp", "udp",
		"lock", "broken_suid", "acl", "rdirplus", "sharecache",
		NULL
	};
	size_t n;
	int i;

	for (i = 0; valued[i]; i++) {
		n = strlen(valued[i]);
		if (!strncmp(opt, valued[i], n) && opt[n] == '=')
			return 1;
	}
	if (!strncmp(opt, "no", 2) && opt[2])
		opt += 2;
	for (i = 0; flags[i]; i++)
		if (!strcmp(opt, flags[i]))
			return 1;
	return 0;
}

static int hsfs_cmdline_proc(void *data, const char *arg, int key,
			_U_ struct fuse_args *outargs)
 {
	struct hsfs_cmdline_opts *hsfs_opts = data;
	int c = 0, ret = 0;

	c = key;
		switch(c) {
		case 'r':
			hsfs_opts->flags |= MS_RDONLY;
			break;
		case 'v':
			++verbose;
			break;
		case 'w':
			hsfs_opts->flags &= ~MS_RDONLY;
			break;
		case 'f':
			hsfs_opts->fg = 1;
			ret = 1;
			break;
		case 'n':
			nomtab = 1;
			break;
		case 's':
			break;		/* sloppy: ignored anyway */
		case FUSE_OPT_KEY_NONOPT:
			if (hsfs_opts->spec)
				ret = 1;	/* mount point */
			else
				hsfs_opts->spec = xstrdup(arg);
			break;
		default:
			if (hsfs_is_mount8_option(arg))
				break;
			if (hsfs_is_nfs_option(arg)) {
				/* for the NFS mount code, not for libfuse */
				ret = fuse_opt_add_opt(&(hsfs_opts->udata), arg);
				break;	/* 0: taken, or -1 */
			}
			/* libfuse's own options (allow_other, ...) are not for
			 * the NFS option parser, which would reject them. */
			if (arg[0] == '-' || hsi_is_fuse_lib_option(arg)) {
				ret = 1;
				break;
			}
			ret = 1;	/* libfuse's, or unknown to it */
			break;
		}
	return ret;
}

static int hsfs_parse_cmdline(struct fuse_args *args,
		struct fuse_cmdline_opts *fuse_opts,
		struct hsfs_cmdline_opts *hsfs_opts)
{
	int ret;

	ret = fuse_opt_parse(args, hsfs_opts, hsfs_cmdline_spec, hsfs_cmdline_proc);
	if (ret != 0)
		goto out_usage;

	/* add back debug and fake options */
	if ((hsfs_opts->debug & HSFS_DEBUG_LIBFUSE))
		ret = fuse_opt_add_arg(args, "-d");
	if (hsfs_opts->fake)
		ret = fuse_opt_add_arg(args, "-f");

	ret = fuse_parse_cmdline(args, fuse_opts);
	if (ret != 0)
		goto out_usage;
	if (fuse_opts->show_help)
		goto out_usage;
	if (fuse_opts->show_version) {
		print_version();
			goto out;
	}

	ret = EX_USAGE;
	if (hsfs_opts->spec == NULL){
		nfs_error(_("%s: no nfs target provided"), progname);
		goto out_usage;
	}
	if (fuse_opts->mountpoint == NULL) {
		nfs_error(_("%s: no mount point provided"), progname);
		goto out_usage;
	}
	/* TODO: Check other options? */
	ret = nfs_parse_devname(hsfs_opts->spec, &hsfs_opts->hostname,
				&hsfs_opts->hostpath);
	if (ret == 0) {
		ret = 1;
		goto out_usage;
	}

	/* Take nfs version errors as mount fail. */
	ret = EX_FAIL;
	if (hsfs_opts->nfsvers != 4 && hsfs_opts->nfsvers != 3
	    && hsfs_opts->nfsvers != 0){
		nfs_error(_("%s: unsupported NFS version: %d"), progname, hsfs_opts->nfsvers);
		goto out;
	}

	return 0;

out_usage:
	exit_usage(ret);
	/* Never reach here... */
out:
	exit(ret);
	return ret;
}

int main(int argc, char **argv)
{
	struct fuse_args args = FUSE_ARGS_INIT(argc, argv);
	struct fuse_cmdline_opts fuse_opts;
	struct hsfs_cmdline_opts hsfs_opts;
	struct fuse_session *se = NULL;
	struct hsfs_super super;
	int err = -1;

	bzero(&hsfs_opts, sizeof(hsfs_opts));
	bzero(&super, sizeof(struct hsfs_super));
	progname = program_invocation_short_name;

	/* It actually never returns errors. */
	err = hsfs_parse_cmdline(&args, &fuse_opts, &hsfs_opts);
	if (err != 0)
		goto out;

	err = hsfs_init();
	if (err)
		goto out;

	err = hsfs_do_mount(&hsfs_opts, &super);
	if (err)
		goto out;
	if (hsfs_opts.fake)
		goto err_out1;

	err = -1;
	se = fuse_session_new(&args, &hsfs_oper, sizeof(hsfs_oper), &super);
	if (se == NULL)
		goto err_out1;
	if (fuse_set_signal_handlers(se) != 0)
	    goto err_out2;
	if (fuse_session_mount(se, fuse_opts.mountpoint) != 0)
	    goto err_out3;
	fuse_daemonize(fuse_opts.foreground);
	/* after the daemonize: threads do not survive a fork */
	hsx_inval_start(&super, se);

	if (fuse_opts.singlethread)
			err = fuse_session_loop(se);
	else {
		struct fuse_loop_config config = {
			.clone_fd = fuse_opts.clone_fd,
			.max_idle_threads = fuse_opts.max_idle_threads,
		};

		err = fuse_session_loop_mt(se, &config);
	}
	hsx_inval_stop(&super);
	fuse_session_unmount(se);
err_out3:
			fuse_remove_signal_handlers(se);
err_out2:
		fuse_session_destroy(se);
err_out1:
	hsfs_do_unmount(&hsfs_opts, &super);
out:
	if (hsfs_opts.udata)
		free(hsfs_opts.udata);
	if (hsfs_opts.spec)
		free(hsfs_opts.spec);
	if (fuse_opts.mountpoint)
		free(fuse_opts.mountpoint);

	fuse_opt_free_args(&args);

	return err ? 1 : 0;
}
