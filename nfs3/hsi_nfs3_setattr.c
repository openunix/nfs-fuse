/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (C) 2012 Zhao Yan, Feng Shuo <steve.shuo.feng@gmail.com>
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

int hsi_nfs3_wcc2fattr(struct wcc_data *wcc, struct nfs_fattr *fattr)
{
	return hsi_nfs3_post2fattr(&(wcc->after), fattr);
}

int hsi_nfs3_setattr(struct hsfs_inode *inode, struct nfs_fattr *fattr, struct hsfs_iattr *attr)
{
	int err = 0;
	struct SETATTR3args args;
	struct SETATTR3res res;
	struct h3_rep rep;
	
	DEBUG_IN("%s", "\n");

	memset(&args, 0, sizeof(args));
	
	hsi_nfs3_getfh3(inode, &args.object);

	if (S_ISSETMODE(attr->valid)) {
		args.new_attributes.mode.set_it = TRUE;
		args.new_attributes.mode.set_mode3_u.mode = attr->mode;
	}
	else
		args.new_attributes.mode.set_it = FALSE;	
 
	if (S_ISSETUID(attr->valid)) {
		args.new_attributes.uid.set_it = TRUE;
		args.new_attributes.uid.set_uid3_u.uid = attr->uid;
	}
	else
		args.new_attributes.uid.set_it = FALSE;
	
	if (S_ISSETGID(attr->valid)) {
		args.new_attributes.gid.set_it = TRUE;
		args.new_attributes.gid.set_gid3_u.gid = attr->gid;
	}
	else
		args.new_attributes.gid.set_it = FALSE;

	if (S_ISSETSIZE(attr->valid)) {
		args.new_attributes.size.set_it = TRUE;
		args.new_attributes.size.set_size3_u.size = attr->size;
	}
	else
		args.new_attributes.size.set_it = FALSE;

	/*
	 * hsx_fuse_stat2iattr() sets HSFS_ATTR_xTIME for any time change and
	 * adds HSFS_ATTR_xTIME_SET unless the caller asked for "now".
	 */
	if (attr->valid & HSFS_ATTR_ATIME) {
		if (S_ISSETATIME(attr->valid)) {
			args.new_attributes.atime.set_it = SET_TO_CLIENT_TIME;
			args.new_attributes.atime.set_atime_u.atime.seconds = attr->atime.tv_sec;
			args.new_attributes.atime.set_atime_u.atime.nseconds = attr->atime.tv_nsec;
		} else
			args.new_attributes.atime.set_it = SET_TO_SERVER_TIME;
	} else
		args.new_attributes.atime.set_it = DONT_CHANGE;

	if (attr->valid & HSFS_ATTR_MTIME) {
		if (S_ISSETMTIME(attr->valid)) {
			args.new_attributes.mtime.set_it = SET_TO_CLIENT_TIME;
			args.new_attributes.mtime.set_mtime_u.mtime.seconds = attr->mtime.tv_sec;
			args.new_attributes.mtime.set_mtime_u.mtime.nseconds = attr->mtime.tv_nsec;
		} else
			args.new_attributes.mtime.set_it = SET_TO_SERVER_TIME;
	} else
		args.new_attributes.mtime.set_it = DONT_CHANGE;

	args.guard.check = FALSE;
	memset(&res, 0, sizeof(res));
	err = hsi_nfs3_call(inode->sb, NFSPROC3_SETATTR, &args, &res, &rep);
	if (err) 
		goto out_no_free;

	if (NFS3_OK != res.status) {
		err = hsi_nfs3_stat_to_errno(res.status);
		ERR("RPC Server returns failed status : %d.\n", err);
		goto out;
	}

	nfs_init_fattr(fattr);
	if (!hsi_nfs3_wcc2fattr(&res.SETATTR3res_u.resok.obj_wcc, fattr)){
		err = EAGAIN;
		ERR("Try again to set file attributes.\n");
		goto out;
	}

 out:
	hsi_nfs3_rep_free(&rep);
 out_no_free:
	DEBUG_OUT("with errno : %d.\n", err);
	return err;
}
