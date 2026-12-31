/* SPDX-License-Identifier: GPL-2.0-or-later */
/**
 * hsx_fuse_open
 * liuyoujin
 */
#include <hsx_fuse.h>
#include <sys/errno.h>
#include "hsi_nfs3.h"
#include "log.h"

#define FI_FH_LEN    10

void hsx_fuse_open (fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
	int err=0;
	uint64_t fh;
	struct hsfs_super *sb = fuse_req_userdata(req);
	struct hsfs_inode *inode;

	DEBUG_IN ("ino : (%lu)  fi->flags:%d",ino, fi->flags);
	if (HSFS_HAS_NOP(sb, open)) {
		/* The protocol keeps its own per-open state (e.g. NFSv4). */
		inode = hsfs_ilookup(sb, ino);
		if (!inode)
			err = ENOENT;
		else
			err = sb->nops->open(inode, fi->flags, &fh);
		if (err) {
			fuse_reply_err(req, err);
		} else {
			fi->fh = fh;
			hsx_silly_open(inode);
			fuse_reply_open(req, fi);
		}
		DEBUG_OUT(" err:%d", err);
		return;
	}

	fh = (uint64_t) malloc (FI_FH_LEN);
	if (!fh){
		err = ENOMEM;
		ERR ("malloc failed:%d\n",err);
		fuse_reply_err(req, err);

	}
	else {
		fi->fh = fh;
		if ((inode = hsfs_ilookup(sb, ino)))
			hsx_silly_open(inode);
		fuse_reply_open(req, fi);
	}
	DEBUG_OUT(" fh:%lu",fh);	
}

