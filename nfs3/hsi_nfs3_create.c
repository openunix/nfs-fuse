/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (C) 2012 Shao Bingyang, Feng Shuo <steve.shuo.feng@gmail.com>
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

#include "hsi_nfs3.h"
#include "hsfs.h"
#include "nfs3.h"
#include "log.h"

#define FULL_MODE (S_IRWXU | S_IRWXG | S_IRWXO)

int hsi_nfs3_create(struct hsfs_inode *hi, struct hsfs_inode **new,
		const char *name, mode_t mode)
{
	struct hsfs_super *sb = hi->sb;
	struct CREATE3args args;
	struct CREATE3res res;
	struct h3_rep rep;
	mode_t cmode = mode & 0xF0000;
	mode_t fmode = mode & FULL_MODE;
	int status = 0;

	DEBUG_IN("MODE = %d", mode);
	
	memset(&args, 0, sizeof(args));
	memset(&res, 0, sizeof(res));

	hsi_nfs3_getfh3(hi, &args.where.dir);
	args.where.name = (char *)name;

	args.how.mode = cmode >> 16;
	if (EXCLUSIVE == args.how.mode) {
		memcpy(args.how.createhow3_u.verf, &hi->ino, NFS3_CREATEVERFSIZE);
	} else {
		struct sattr3 sattr;
		memset(&sattr, 0, sizeof(struct sattr3));
		sattr.mode.set_it = 1;
		sattr.mode.set_mode3_u.mode = fmode;
		sattr.uid.set_it = 1;
		sattr.uid.set_uid3_u.uid = hi->i_uid;
		sattr.gid.set_it = 1;
		sattr.gid.set_gid3_u.gid = hi->i_gid;
		sattr.size.set_it = 0;
		sattr.atime.set_it = SET_TO_SERVER_TIME;
		sattr.mtime.set_it = SET_TO_SERVER_TIME;

		args.how.createhow3_u.obj_attributes = sattr;
	}
	
	status = hsi_nfs3_call(sb, NFSPROC3_CREATE, &args, &res, &rep);
	if (status)
		goto out;

	if (NFS3_OK != res.status) {
		status = hsi_nfs3_stat_to_errno(res.status);
		goto out_free;
	}

	*new = hsi_nfs3_handle_create(sb,
		res.CREATE3res_u.resok.obj.handle_follows ?
			&res.CREATE3res_u.resok.obj.post_op_fh3_u.handle : NULL,
		res.CREATE3res_u.resok.obj_attributes.attributes_follow ?
			&res.CREATE3res_u.resok.obj_attributes.post_op_attr_u.attributes : NULL);
	if(IS_ERR(*new)){
		status = PTR_ERR(*new);
		*new = NULL;
		goto out_free;
	}

	if (EXCLUSIVE == args.how.mode) {
		struct hsfs_iattr sattr = (*new)->iattr;
		sattr.mode = fmode;
		S_SETMODE(&sattr);
		status = hsi_nfs_setattr(*new, &sattr);
	}

out_free:
	hsi_nfs3_rep_free(&rep);
out:
	DEBUG_OUT("Out of hsi_nfs3_create, with STATUS = %d", status);
	return status;
	
}
