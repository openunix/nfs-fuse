/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (C) 2012 Sun Xiaobin, Feng Shuo <steve.shuo.feng@gmail.com>
 *
 * This file is part of HSFS.
 *
 * HSFS is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 2 of the License, or
 * (at your option) any later version.
 *
 * HSFS is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with HSFS.  If not, see <http://www.gnu.org/licenses/>.
 */
#include <errno.h>
#include "hsi_nfs3.h"
#define MNTNAMLEN 255

int
hsi_nfs3_link(struct hsfs_inode *inode, struct hsfs_inode *newparent,
	      const char *name)
{
	int err=0;
	struct LINK3args args;
	struct LINK3res res;
	struct h3_rep rep;
	struct nfs_fattr fattr;

	DEBUG_IN("Link from (%lu:%lu) to (%lu:%lu)", inode->ino,
		 (unsigned long)inode->private, newparent->ino,
		 (unsigned long)newparent->private);

	memset(&args, 0, sizeof(args));
	memset(&res, 0, sizeof(res));

	if(strlen(name) > NAME_MAX){
		ERR("%s is too long \n",name);
		err=ENAMETOOLONG;
		goto out2;
	}

	hsi_nfs3_getfh3(inode, &args.file);
	hsi_nfs3_getfh3(newparent, &args.link.dir);
	args.link.name=(char *)name;

	err=hsi_nfs3_call(newparent->sb, NFSPROC3_LINK, &args, &res, &rep);
	if(err)
		goto out2;

	if(res.status){
		ERR("Call NFS3 Server Failure (%d) \n", res.status);
		err=hsi_nfs3_stat_to_errno(res.status);
		goto out1;
	}

	nfs_init_fattr(&fattr);
	hsi_nfs3_post2fattr(&res.LINK3res_u.resok.file_attributes, &fattr);

	if (!(fattr.valid & NFS_ATTR_FATTR))
		err = hsi_nfs3_getattr(inode, NULL);
	else
		err = nfs_refresh_inode(inode, &fattr);

out1:
	hsi_nfs3_rep_free(&rep);
out2:
	DEBUG_OUT("  err:%d",err);
	return err;
}
