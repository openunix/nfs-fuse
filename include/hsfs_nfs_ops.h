/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * This file is part of nfs-fuse, the FUSE implementation of NFS Client.
 *
 * Protocol dispatch layer: the FUSE low-level handlers (fuse/hsx_fuse_*.c)
 * call the NFS protocol implementation through struct hsfs_nfs_ops, which is
 * selected per mount (sb->nops) instead of calling hsi_nfs3_*() directly.
 *
 * Every operation returns 0 or a positive errno.  An operation that a
 * protocol does not implement is left NULL and HSFS_NOP() reports ENOSYS.
 */
#ifndef _HSFS_NFS_OPS_H_
#define _HSFS_NFS_OPS_H_

#include <errno.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "hsfs.h"

struct posix_acl;

struct hsfs_nfs_ops {
	const char *name;

	/* attributes and namespace */
	int (*getattr)(struct hsfs_inode *inode, struct stat *st);
	int (*lookup)(struct hsfs_inode *parent, struct hsfs_inode **new,
		      const char *name);
	int (*readlink)(struct hsfs_inode *inode, char **link);
	int (*access)(struct hsfs_inode *inode, int mask);
	int (*statfs)(struct hsfs_inode *inode);

	/* directories */
	int (*readdir)(struct hsfs_inode *parent, unsigned int count,
		       uint64_t cookie, struct hsfs_readdir_ctx **hrc);
	int (*readdir_plus)(struct hsfs_inode *parent, unsigned int count,
			    uint64_t cookie, struct hsfs_readdir_ctx **hrc,
			    unsigned int maxcount);

	/* data */
	int (*read)(struct hsfs_rw_info *rw);
	int (*write)(struct hsfs_rw_info *rw);

	/*
	 * Optional per-open state.  When both are NULL the generic FUSE
	 * open/release code is used (NFSv3 is stateless).
	 */
	int (*open)(struct hsfs_inode *inode, int flags, uint64_t *fh);
	void (*release)(struct hsfs_inode *inode, uint64_t fh);

	/*
	 * Create and open a regular file in one step (NFSv4 OPEN with CREATE);
	 * @flags are the open(2) flags, *@fh the per-open state.  Used instead
	 * of create() when present.
	 */
	int (*create_open)(struct hsfs_inode *parent, struct hsfs_inode **new,
			   const char *name, mode_t mode, int flags,
			   uint64_t *fh);
	/* fsync(2): 0 when the data is already stable, else NULL (ENOSYS) */
	int (*fsync)(struct hsfs_inode *inode, uint64_t fh, int datasync);
	/* close(2): make the data of this file stable; NULL: nothing to do */
	int (*flush)(struct hsfs_inode *inode, uint64_t fh);

	/* namespace changes */
	int (*create)(struct hsfs_inode *parent, struct hsfs_inode **new,
		      const char *name, mode_t mode);
	int (*mkdir)(struct hsfs_inode *parent, struct hsfs_inode **new,
		     const char *name, mode_t mode);
	int (*mknod)(struct hsfs_inode *parent, struct hsfs_inode **new,
		     const char *name, mode_t mode, dev_t rdev);
	int (*symlink)(struct hsfs_inode *parent, struct hsfs_inode **new,
		       const char *link, const char *name);
	int (*link)(struct hsfs_inode *inode, struct hsfs_inode *newparent,
		    const char *name);
	int (*unlink)(struct hsfs_inode *parent, const char *name);
	int (*rmdir)(struct hsfs_inode *parent, const char *name);
	int (*rename)(struct hsfs_inode *parent, const char *name,
		      struct hsfs_inode *newparent, const char *newname);

	/* POSIX ACLs */
	int (*getxattr)(struct hsfs_inode *inode, unsigned int mask,
			struct posix_acl **pbuf, int type);
	int (*setxattr)(struct hsfs_inode *inode, const char *value, int type,
			size_t size);
};

/*
 * Call operation @op of the protocol selected for @sb, or yield ENOSYS if the
 * protocol does not provide it.
 */
#define HSFS_NOP(sb, op, ...)						\
	(((sb)->nops && (sb)->nops->op) ?				\
	 (sb)->nops->op(__VA_ARGS__) : ENOSYS)

#define HSFS_HAS_NOP(sb, op) ((sb)->nops && (sb)->nops->op)

#endif /* _HSFS_NFS_OPS_H_ */
