/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (C) 2012 Shou Xiaoyun, Feng Shuo <steve.shuo.feng@gmail.com>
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

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>

#include "hsi_nfs3.h"

/*
 * Map file type to S_IFMT bits
 */
static const mode_t nfs_type2fmt[] = {
	[NF3REG] = S_IFREG,
	[NF3DIR] = S_IFDIR,
	[NF3BLK] = S_IFBLK,
	[NF3CHR] = S_IFCHR,
	[NF3LNK] = S_IFLNK,
	[NF3SOCK] = S_IFSOCK,
	[NF3FIFO] = S_IFIFO,
};

void hsi_nfs3_fattr2fattr(struct fattr3 *f, struct nfs_fattr *t)
{
	unsigned int type, minor, major;
	mode_t fmode;
	
	if(f->type > NF3FIFO)
		type = 0;
	else
		type = f->type;
	fmode = nfs_type2fmt[type];
	
	t->mode = (f->mode & ~S_IFMT) | fmode;
	t->nlink = f->nlink;
	t->uid = f->uid;
	t->gid = f->gid;
	t->size = f->size;
	t->du.nfs3.used = f->used;
	
	major = f->rdev.specdata1;
	minor = f->rdev.specdata2;
	t->rdev = makedev(major, minor);
	if ((unsigned)major(t->rdev) != major ||
	    (unsigned)minor(t->rdev) != minor)
		t->rdev = 0;
	
	t->fsid.major = f->fsid;
	t->fsid.minor = 0;
	t->fileid = f->fileid;
	
	hsi_nfs3_time2spec(&(f->atime), &(t->atime));
	hsi_nfs3_time2spec(&(f->mtime), &(t->mtime));
	hsi_nfs3_time2spec(&(f->ctime), &(t->ctime));
	
	t->valid |= NFS_ATTR_FATTR_V3;
}

int hsi_nfs3_post2fattr(struct post_op_attr *p, struct nfs_fattr *t)
{
	if (p->attributes_follow)
		hsi_nfs3_fattr2fattr(&(p->post_op_attr_u.attributes), t);
	
	return p->attributes_follow;
}


int hsi_nfs3_lookup(struct hsfs_inode *parent,struct hsfs_inode **new, 
		    const char *name)
{
	struct hsfs_super *sb = parent->sb;
	struct LOOKUP3args args;
	struct LOOKUP3res res;
	struct h3_rep rep;

	struct nfs_fattr fattr;
	struct nfs_fh name_fh;
	
	int st = 0, err = 0;

	memset(&args, 0, sizeof(args));
	memset(&res, 0, sizeof(res));

	DEBUG_IN("P_I(%p:%llu)", parent, parent->ino);

	if (!strcmp(name, ".")) {
		/* open_by_handle_at(): the kernel asks for "." of an inode it
		 * has no name for, which may be a file; the server cannot
		 * look "." up in a file.  It is the inode itself. */
		struct stat st;

		err = hsi_nfs3_getattr(parent, &st);
		if (!err)
			*new = parent;
		goto out;
	}

	hsi_nfs3_getfh3(parent, &args.what.dir);

	args.what.name = (char *)name;
	err = hsi_nfs3_call(sb, NFSPROC3_LOOKUP, &args, &res, &rep);

	if (err) 
		goto out;

	st = res.status;
	if (NFS3_OK != st){
		ERR("Path (%s) on Server is not "
			"accessible: (%d).",name,st);
		err = hsi_nfs3_stat_to_errno(st);
		hsi_nfs3_rep_free(&rep);
		goto out;
	}

	nfs_init_fattr(&fattr);
	hsi_nfs3_post2fattr(&res.LOOKUP3res_u.resok.obj_attributes, &fattr);
	nfs_copy_fh3(&name_fh, res.LOOKUP3res_u.resok.object.data.data_len,
		     res.LOOKUP3res_u.resok.object.data.data_val);
	
	*new = hsi_nfs_fhget(parent->sb, &name_fh, &fattr);

	hsi_nfs3_rep_free(&rep);
out:
	DEBUG_OUT("with %d, New inode at %p", err, *new);

	return(err);
}
