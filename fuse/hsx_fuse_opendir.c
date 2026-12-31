/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 *hsx_fuse_opendir.c
 */

#include <hsx_fuse.h>
#include "hsi_nfs3.h"

void hsx_fuse_opendir(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
	struct hsfs_super *sb = NULL;
	struct hsfs_inode *parent = NULL;
	int err = 0;

	DEBUG_IN("%s.","hsx_fuse_opendir");
	sb = fuse_req_userdata(req);
	if(!sb){
		ERR("%s gets hsfs_super fails \n", progname);
		err = ENOENT;
		goto out;
	}

	parent = hsfs_ilookup(sb, ino);
	if(!parent){
		ERR("%s gets file handle fails \n", progname);
		err = ENOENT;
		goto out;
	}

	hsx_silly_open(parent);
	fuse_reply_open(req, fi);

out:	
	if(err != 0)
	{
		fuse_reply_err(req, err);
	}

	DEBUG_OUT("Open dir fails: %d.", err);
	return;
}


void hsx_fuse_releasedir(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
	struct hsfs_inode *inode = hsfs_ilookup(fuse_req_userdata(req), ino);

	(void)fi;
	if (inode)
		hsx_silly_release(inode);
	fuse_reply_err(req, 0);
}
