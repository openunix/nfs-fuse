/* SPDX-License-Identifier: GPL-2.0-or-later */
/**
 * hsx_fuse_release
 * liuyoujin
 */
#include <hsx_fuse.h>
#include <sys/errno.h>
#include "hsi_nfs3.h"
#include "log.h"

void hsx_fuse_release (fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
	struct hsfs_super *sb = fuse_req_userdata(req);
	struct hsfs_inode *inode;

	DEBUG_IN ("ino (%lu) , fi->flags:%d",ino, fi->flags);
	if (HSFS_HAS_NOP(sb, release)) {
		sb->nops->release(hsfs_ilookup(sb, ino), fi->fh);
	} else if (fi->fh != 0){
		free ((void *)fi->fh);
	}
	if ((inode = hsfs_ilookup(sb, ino)))
		hsx_silly_release(inode);
	fuse_reply_err(req, 0);
	DEBUG_OUT(" fi->flags:%d",fi->flags);
}
