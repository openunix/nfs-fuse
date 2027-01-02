/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * This file is part of nfs-fuse, the FUSE implementation of NFS Client.
 * Copyright (C) 2024 by Feng Shuo <steve.shuo.feng@gmail.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/*
 * This contains all the hsfs_ functions calling libnfs.
 */
#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include <errno.h>

#include <nfsc/libnfs.h>
#include "hsfs.h"

#include "xcommon.h"
#include "nls.h"

#include "hsfs_nfs.h"
#include "hsi_nfs3.h"
#include "hsi_nfs4.h"

/*
 * The NFS options of an NFSv4 mount (what nfs3/hsfs_nfs3.c reads for NFSv3):
 * the transfer sizes and the attribute cache times.  Those that mean nothing
 * to this client (soft, hard, intr, cto, ...) are accepted, as mount.nfs does;
 * what would change behaviour that is not there (proto=udp, ...) is refused.
 * Returns 0, or -1 after a message.
 */
static int hsfs_nfs4_options(const char *udata, struct hsfs_super *sb,
			     unsigned int *rsize, unsigned int *wsize)
{
	char *opts, *opt, *save = NULL;
	int ret = 0;

	if (!udata || !*udata)
		return 0;
	opts = xstrdup(udata);
	for (opt = strtok_r(opts, ",", &save); opt;
	     opt = strtok_r(NULL, ",", &save)) {
		char *eq = strchr(opt, '=');
		long val = 0;

		if (eq) {
			*eq++ = '\0';
			val = strtol(eq, NULL, 10);
		}
		if (!strcmp(opt, "rsize"))
			*rsize = val;
		else if (!strcmp(opt, "wsize"))
			*wsize = val;
		else if (!strcmp(opt, "acregmin"))
			sb->acregmin = val;
		else if (!strcmp(opt, "acregmax"))
			sb->acregmax = val;
		else if (!strcmp(opt, "acdirmin"))
			sb->acdirmin = val;
		else if (!strcmp(opt, "acdirmax"))
			sb->acdirmax = val;
		else if (!strcmp(opt, "actimeo"))
			sb->acregmin = sb->acregmax = sb->acdirmin =
				sb->acdirmax = val;
		else if (!strcmp(opt, "proto") && eq && strcmp(eq, "tcp")) {
			nfs_error(_("%s: proto=%s is not supported, use tcp."),
				  progname, eq);
			ret = -1;
		} else if (!strcmp(opt, "udp")) {
			nfs_error(_("%s: udp is not supported, use tcp."),
				  progname);
			ret = -1;
		}
		/* timeo, retrans, port, soft, hard, intr, tcp, cto, lock, ...:
		 * nothing to do, or nothing this client can change. */
	}
	free(opts);
	return ret;
}

/* TODO: Should some part of codes be in hsfs_main.c? This should equal
 to nfs4_get_sb()/nfs_get_sb() in Linux 2.6 */
int hsfs_do_mount(struct hsfs_cmdline_opts *hsfs_opts,
		  struct hsfs_super *sb)
{
	struct nfs_context *nfs;
	struct nfs_fattr fattr;
	struct nfs_fh nfh;
	unsigned int rsize = 0, wsize = 0;	/* 0: what the server offers */
	int err = EX_SYSERR;

	/* Temporary short cut for NFSv3 */
	sb->version = hsfs_opts->nfsvers;
	if (hsfs_opts->nfsvers != 4)
		return nfs3_do_mount(hsfs_opts, sb);

	if (hsfs_nfs4_options(hsfs_opts->udata, sb, &rsize, &wsize))
		return EX_USAGE;

	nfs = nfs_init_context();
	if (nfs == NULL) {
		nfs_error(_("%s: Failed to init libnfs: %d"), progname, errno);
		goto out;
	}
	if (hsfs_opts->nfsvers) {
		err = nfs_set_version(nfs, 4);
		if (err) {
			err = EX_FAIL;
			goto out2;
		}
	}
	if ((hsfs_opts->debug & HSFS_DEBUG_LIBNFS))
		nfs_set_debug(nfs, hsfs_opts->debug & HSFS_DEBUG_LIBNFS);
	/*
	 * A server restart closes the connection: connect again and resend what
	 * was in flight.  Each call has its own time limit (hsi_nfs4_rpc.c), so
	 * "forever" does not hang the caller.
	 */
	nfs_set_autoreconnect(nfs, -1);

	/* TODO: Should be a loop for some times and then go background if needed */
	err = hsi_nfs4_mount(nfs, hsfs_opts->hostname, hsfs_opts->hostpath,
			     &nfh, &fattr);
	if (err) {
		nfs_error(_("%s: mount of %s:%s failed: %s"), progname,
			  hsfs_opts->hostname, hsfs_opts->hostpath,
			  strerror(err));
		err = EX_FAIL;
		goto out1;
	}

	if ((hsfs_opts->debug & HSFS_DEBUG_OPMOUNT))
		hsfs_log_fattr(&fattr);

	if ((hsfs_opts->debug & HSFS_DEBUG_OPMOUNT))
		hsfs_log_nfsfh(&nfh);

	/* rsize and wsize can only make the transfers smaller */
	if (!rsize || rsize > nfs_get_readmax(nfs))
		rsize = nfs_get_readmax(nfs);
	if (!wsize || wsize > nfs_get_writemax(nfs))
		wsize = nfs_get_writemax(nfs);
	err = hsi_nfs4_fill_super(sb, nfs, &nfh, rsize, wsize);
	if (err) {
		nfs_error(_("%s: Failed to initialize: %d"), progname, err);
		err = EX_SYSERR;
		goto out1;
	}

	if ((hsfs_opts->debug & HSFS_DEBUG_OPMOUNT))
		hsfs_log_super(sb);

	return 0;
out2:
	nfs_error(_("%s: %s"), progname, nfs_get_error(nfs));
out1:
	nfs_destroy_context(nfs);
out:
	return err;
}

int hsfs_do_unmount(struct hsfs_cmdline_opts *hsfs_opts,
		    struct hsfs_super *sb)
{
	if (hsfs_opts->nfsvers != 4)
		return nfs3_do_unmount(hsfs_opts, sb);
	/* NFSv4 has no mount protocol to undo; stop the lease renewal and
	 * drop the connection. */
	hsi_nfs4_shutdown();
	if (sb->private) {
		nfs_destroy_context(sb->private);
		sb->private = NULL;
	}
	return 0;
}