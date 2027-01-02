/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Copyright (C) 2012-2026 Feng Shuo <steve.shuo.feng@gmail.com>
 *
 * This file is part of nfs-fuse.
 *
 * nfs-fuse is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free
 * Software Foundation, either version 3 of the License, or (at your option)
 * any later version.
 *
 * nfs-fuse is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with nfs-fuse.  If not, see <http://www.gnu.org/licenses/>.
 */

/*
 * NFS inodes, shared by NFSv3 and NFSv4.
 *
 * struct nfs_inode wraps a struct hsfs_inode with what NFS adds to it: the
 * file id and file handle (and, for NFSv4, where the file was last seen).
 * The inode cache itself is in lib/hsfs_inode.c; this file knows how to find
 * an inode by file handle, how to fill it from the attributes the server
 * returned, and how to change attributes.
 */

#include <hsfs/err.h>
#include <hsfs_nfs.h>

/* Set when a file system starts a request: who is asking (see hsfs.h). */
__thread struct hsfs_caller hsfs_caller;

/* ---- allocation ---- */

struct hsfs_inode *nfs_alloc_inode(struct hsfs_super *sb _U_)
{
	struct nfs_inode *nfsi = calloc(1, sizeof(*nfsi));

	if (!nfsi)
		return NULL;
	DEBUG("Alloc NFS Inode at %p, HSFS at %p", nfsi, &nfsi->hsfs_inode);
	return &nfsi->hsfs_inode;
}

void nfs_destroy_inode(struct hsfs_inode *inode)
{
	struct nfs_wlog *w = NFS_I(inode)->wlog;

	if (w) {
		while (w->ext) {
			struct nfs_wext *e = w->ext;

			w->ext = e->next;
			free(e);
		}
		pthread_mutex_destroy(&w->lock);
		free(w);
	}
	free(NFS_I(inode)->pname);
	free(NFS_I(inode));
}

/* ---- keeping the inode in step with the server ---- */

/* Take over the attributes the server returned (whatever they were before). */
static void nfs_fill_inode(struct hsfs_inode *inode, const struct nfs_fattr *fattr)
{
	inode->i_mode = fattr->mode;
	inode->i_atime = fattr->atime;
	inode->i_mtime = fattr->mtime;
	inode->i_ctime = fattr->ctime;
	inode->i_size = nfs_size_to_off_t(fattr->size);
	inode->i_nlink = fattr->nlink;
	inode->i_uid = fattr->uid;
	inode->i_gid = fattr->gid;

	/* NFSv4 change attribute, to see later whether somebody else wrote */
	if (fattr->valid & NFS_ATTR_FATTR_CHANGE) {
		NFS_I(inode)->change_attr = fattr->change_attr;
		NFS_I(inode)->change_valid = 1;
	}

	/* the blocks in 512 byte units */
	if (fattr->valid & (NFS_ATTR_FATTR_V3 | NFS_ATTR_FATTR_V4))
		inode->i_blocks = nfs_calc_block_size(fattr->du.nfs3.used);
	else
		inode->i_blocks = fattr->du.nfs2.blocks;
}

static int same_time(const struct timespec *a, const struct timespec *b)
{
	return a->tv_sec == b->tv_sec && a->tv_nsec == b->tv_nsec;
}

/*
 * Did somebody else change the data of this file since we last looked?
 *
 * The attributes in @fattr are what the server has now, the inode has what we
 * took over last.  A difference is our own doing if the reply to one of our
 * changes says so: NFSv3 sends the attributes from before the change (wcc
 * data), they are those we have if nobody else came in between.  NFSv4 has a
 * before value only for directories, so what our own changes return
 * (NFS_ATTR_FATTR_OWNOP) is taken over without a check.  Anything else (GETATTR,
 * LOOKUP, OPEN, ...) is compared with what we have: the change attribute for
 * NFSv4, the size, modification and change time for NFSv3.  (The change time
 * is there because a write can leave size and modification time as they
 * were, and the kernel, which looks at those two, cannot see it.  It also
 * moves for a chmod or a link made by somebody else, which costs a needless
 * re-read of the file, never a stale one.)
 *
 * Only files and symbolic links are checked; what the kernel keeps of a
 * directory is names and attributes and it drops those by timeout.
 */
static int nfs_data_changed_elsewhere(struct hsfs_inode *inode,
				      const struct nfs_fattr *fattr)
{
	struct nfs_inode *nfsi = NFS_I(inode);
	int v4 = (fattr->valid & NFS_ATTR_FATTR_CHANGE) != 0;

	if (!S_ISREG(inode->i_mode) && !S_ISLNK(inode->i_mode))
		return 0;
	if (fattr->valid & NFS_ATTR_FATTR_OWNOP)
		return 0;

	if (v4) {
		if (!nfsi->change_valid)
			return 0;
		if ((fattr->valid & NFS_ATTR_FATTR_PRECHANGE) &&
		    fattr->pre_change_attr == nfsi->change_attr)
			return 0;
		return fattr->change_attr != nfsi->change_attr;
	}

	if (nfs_size_to_off_t(fattr->size) == i_size_read(inode) &&
	    same_time(&fattr->mtime, &inode->i_mtime) &&
	    same_time(&fattr->ctime, &inode->i_ctime))
		return 0;	/* nothing changed */
	if ((fattr->valid & NFS_ATTR_FATTR_PREMTIME) &&
	    (fattr->valid & NFS_ATTR_FATTR_PRECTIME) &&
	    (fattr->valid & NFS_ATTR_FATTR_PRESIZE) &&
	    nfs_size_to_off_t(fattr->pre_size) == i_size_read(inode) &&
	    same_time(&fattr->pre_mtime, &inode->i_mtime) &&
	    same_time(&fattr->pre_ctime, &inode->i_ctime))
		return 0;	/* we made it, nobody came in between */
	return 1;
}

/*
 * The server sent new attributes for an inode we have.  Refuse them (ESTALE)
 * if they belong to another file or another type of file; the file handle
 * has been reused.
 */
static int nfs_update_inode(struct hsfs_inode *inode, struct nfs_fattr *fattr)
{
	if (NFS_I(inode)->fileid != fattr->fileid)
		return -ESTALE;
	if ((inode->i_mode & S_IFMT) != (fattr->mode & S_IFMT))
		return -ESTALE;

	if (nfs_data_changed_elsewhere(inode, fattr) && inode->sb->invalidate)
		inode->sb->invalidate(inode->sb, inode->ino);
	nfs_fill_inode(inode, fattr);
	return 0;
}

/* Update an inode from attributes returned by a call, if there are any. */
int nfs_refresh_inode(struct hsfs_inode *inode, struct nfs_fattr *fattr)
{
	if ((fattr->valid & NFS_ATTR_FATTR) == 0)
		return 0;
	return nfs_update_inode(inode, fattr);
}

/* ---- finding an inode by file handle ---- */

struct nfs_find_desc {
	struct nfs_fh *fh;
	struct nfs_fattr *fattr;
};

/*
 * test() of the inode cache: same file id, same file handle, still usable.
 * Two inodes may have the same file id (re-exports), the handle tells them
 * apart.
 */
static int nfs_find_actor(struct hsfs_inode *inode, void *opaque)
{
	struct nfs_find_desc *desc = opaque;

	if (NFS_FILEID(inode) != desc->fattr->fileid)
		return 0;
	if (nfs_compare_fh(NFS_FH(inode), desc->fh))
		return 0;
	if (is_bad_inode(inode) || NFS_STALE(inode))
		return 0;

	DEBUG("NFS Find HSFS Inode(%p) with (ID:%llu, FH:%p)", inode,
	      (unsigned long long)desc->fattr->fileid, desc->fh);
	return 1;
}

/* set() of the inode cache: remember who the new inode is. */
static int nfs_init_locked(struct hsfs_inode *inode, void *opaque)
{
	struct nfs_find_desc *desc = opaque;

	set_nfs_fileid(inode, desc->fattr->fileid);
	nfs_copy_fh(NFS_FH(inode), desc->fh);

	DEBUG("NFS Init HSFS Inode(%p) with (ID:%llu, FH:%p)", inode,
	      (unsigned long long)desc->fattr->fileid, desc->fh);
	return 0;
}

/*
 * The inode for a file handle: the cached one, brought up to date, or a new
 * one.  Returns an error pointer (see hsfs/err.h) if the server's attributes
 * are unusable.
 */
struct hsfs_inode *
hsi_nfs_fhget(struct hsfs_super *sb, struct nfs_fh *fh, struct nfs_fattr *fattr)
{
	struct nfs_find_desc desc = { .fh = fh, .fattr = fattr };
	struct hsfs_inode *inode;

	DEBUG_IN("(%p, %p, %p)", sb, fh, fattr);

	if ((fattr->valid & NFS_ATTR_FATTR) == 0)
		return ERR_PTR(-ENOENT);

	if (!fattr->nlink) {
		ERR("NFS: Buggy server - nlink == 0!\n");
		return ERR_PTR(-ENOENT);
	}

	inode = hsfs_iget5_locked(sb, fattr->fileid, nfs_find_actor,
				  nfs_init_locked, &desc);
	if (inode == NULL)
		return ERR_PTR(-ENOMEM);

	if (inode->i_state & I_NEW) {
		set_nfs_fileid(inode, fattr->fileid);
		nfs_fill_inode(inode, fattr);
		if ((S_ISCHR(inode->i_mode) || S_ISBLK(inode->i_mode)) &&
		    (fattr->valid & NFS_ATTR_FATTR_RDEV))
			inode->i_rdev = fattr->rdev;
		hsfs_unlock_new_inode(inode);
	} else {
		nfs_refresh_inode(inode, fattr);
	}

	DEBUG_OUT("I(%p:%lu)", inode, inode->private);
	return inode;
}

/* ---- changing attributes ---- */

#define NFS_VALID_ATTRS (HSFS_ATTR_MODE | HSFS_ATTR_UID | HSFS_ATTR_GID | \
			 HSFS_ATTR_SIZE | HSFS_ATTR_ATIME | \
			 HSFS_ATTR_ATIME_SET | HSFS_ATTR_MTIME | \
			 HSFS_ATTR_MTIME_SET)

/*
 * Change attributes on the server through the protocol's setattr, and take
 * over the attributes that come back.  A change that would change nothing is
 * not sent.
 */
int hsi_nfs_setattr(struct hsfs_inode *inode, struct hsfs_iattr *attr)
{
	struct nfs_fattr fattr;
	int error;

	/* truncating to the size it has, or a non-file, is no change */
	if ((attr->valid & HSFS_ATTR_SIZE) &&
	    (!S_ISREG(inode->i_mode) || attr->size == i_size_read(inode)))
		attr->valid &= ~HSFS_ATTR_SIZE;

	attr->valid &= NFS_VALID_ATTRS;
	if (attr->valid == 0)
		return 0;

	nfs_init_fattr(&fattr);
	/* XXX the protocol is chosen by the superblock's ops */
	error = inode->sb->sop->setattr(inode, &fattr, attr);
	if (error == 0)
		nfs_refresh_inode(inode, &fattr);
	return error;
}

/*
 * Apply a change that was just made on the server to the cached inode, for
 * callers that do not get attributes back (exclusive creates, for example).
 */
void nfs_setattr_update_inode(struct hsfs_inode *inode, struct hsfs_iattr *attr)
{
	if (attr->valid & HSFS_ATTR_MODE)
		inode->i_mode = (inode->i_mode & ~(mode_t)07777) |
				(attr->mode & 07777);
	if (attr->valid & HSFS_ATTR_UID)
		inode->i_uid = attr->uid;
	if (attr->valid & HSFS_ATTR_GID)
		inode->i_gid = attr->gid;
	if (attr->valid & HSFS_ATTR_SIZE)
		inode->i_size = attr->size;
}
