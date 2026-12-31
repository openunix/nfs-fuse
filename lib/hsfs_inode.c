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
 * The inode cache.
 *
 * Every inode the file system has told the kernel about lives in two hash
 * tables of its superblock: by the number we made up for it (id_table, which
 * is the FUSE node id) and by the key the protocol code gives (fh_table, the
 * hash of the file id; the protocol code compares the file handle itself).
 * Numbers are handed out from a counter that skips numbers still in use.
 *
 * There is no locking here: the callers serialise (one global RPC lock).
 */

#include <hsfs.h>

/* ---- start up ---- */

unsigned int HSFS_PAGE_SIZE;

int hsfs_init()
{
	HSFS_PAGE_SIZE = sysconf(_SC_PAGE_SIZE);

	return 0;
}

/* Its address is the base of the error pointers of hsfs/err.h. */
struct hsfs_inode bad_hsfs_inode = {
	.ino = 0,
};

int hsfs_init_icache(struct hsfs_super *sb)
{
	hash_init(sb->id_table);
	hash_init(sb->fh_table);
	return 0;
}

/* ---- attributes ---- */

void hsfs_unlock_new_inode(struct hsfs_inode *inode)
{
	inode->i_state &= ~I_NEW;
}

/* Copy the attributes of an inode to a struct stat. */
void hsfs_generic_fillattr(struct hsfs_inode *inode, struct stat *stat)
{
	stat->st_ino = inode->real_ino;
	stat->st_mode = inode->i_mode;
	/* a file that is removed but still open has no name left */
	stat->st_nlink = (inode->silly_name || inode->i_gone) ? 0 : inode->i_nlink;
	stat->st_uid = inode->i_uid;
	stat->st_gid = inode->i_gid;
	stat->st_rdev = inode->i_rdev;
#if defined(HAVE_STRUCT_STAT_ST_ATIM)
	stat->st_atim = inode->i_atime;
	stat->st_mtim = inode->i_mtime;
	stat->st_ctim = inode->i_ctime;
#elif defined(HAVE_STRUCT_STAT_ST_ATIMESPEC)
	stat->st_atimespec = inode->i_atime;
	stat->st_mtimespec = inode->i_mtime;
	stat->st_ctimespec = inode->i_ctime;
#else
	stat->st_atime = inode->i_atime.tv_sec;
	stat->st_mtime = inode->i_mtime.tv_sec;
	stat->st_ctime = inode->i_ctime.tv_sec;
#endif
	stat->st_size = inode->i_size;
	stat->st_blocks = inode->i_blocks;
	stat->st_blksize = (1 << inode->i_blkbits);
}

/* In future, we should put this into VFS_OPS */
extern int hsi_nfs_setattr(struct hsfs_inode *inode, struct hsfs_iattr *sattr);

int hsfs_ll_setattr(struct hsfs_inode *inode, struct hsfs_iattr *sattr)
{
	return hsi_nfs_setattr(inode, sattr);
}

/* ---- allocation ---- */

static void free_inode(struct hsfs_inode *inode)
{
	free(inode->silly_name);
	if (inode->sb->sop->destroy_inode)
		inode->sb->sop->destroy_inode(inode);
	else
		free(inode);
}

/* A new, empty inode; the file system's own allocator may make it larger. */
static struct hsfs_inode *new_inode(struct hsfs_super *sb)
{
	struct hsfs_inode *inode;

	if (sb->sop->alloc_inode)
		inode = sb->sop->alloc_inode(sb);
	else
		inode = calloc(1, sizeof(*inode));
	if (!inode)
		return NULL;

	inode->sb = sb;
	inode->generation = 0;
	inode->private = 0;
	inode->i_opens = 0;
	inode->silly_dir = NULL;
	inode->silly_name = NULL;
	inode->i_gone = 0;
	inode->ino = 0;
	inode->i_blocks = 0;
	inode->i_nlink = 1;
	inode->i_blkbits = sb->bsize_bits;
	return inode;
}

/* ---- lookup ---- */

/* The inode with this number, or NULL. */
static struct hsfs_inode *find_by_id(struct hsfs_super *sb, uint64_t id)
{
	struct hsfs_inode *inode = NULL;
	struct hlist_node *node = NULL;

	hash_for_each_possible(sb->id_table, inode, node, id_hash, id) {
		if (inode->ino == id)
			return inode;
	}
	return NULL;
}

/* The inode in the bucket of key for which test() says yes, or NULL. */
static struct hsfs_inode *
find_by_key(struct hsfs_super *sb, unsigned long key,
	    int (*test)(struct hsfs_inode *, void *), void *data)
{
	struct hsfs_inode *inode = NULL;
	struct hlist_node *node = NULL;

	hash_for_each_possible(sb->fh_table, inode, node, fh_hash, key) {
		DEBUG_V("Find Inode(%p:%lu)", inode, inode->private);
		if (test(inode, data))
			return inode;
	}
	return NULL;
}

/* The inode with the number the kernel knows it by (FUSE node id). */
struct hsfs_inode *hsfs_ilookup(struct hsfs_super *sb, uint64_t ino)
{
	return find_by_id(sb, ino);
}

/*
 * The inode that test() accepts, or a new one that set() has filled in.
 * A new inode comes back with I_NEW set; the caller fills in its attributes
 * and calls hsfs_unlock_new_inode().
 */
struct hsfs_inode *
hsfs_iget5_locked(struct hsfs_super *sb, unsigned long hashval,
		  int (*test)(struct hsfs_inode *, void *),
		  int (*set)(struct hsfs_inode *, void *), void *data)
{
	struct hsfs_inode *inode;

	inode = find_by_key(sb, hashval, test, data);
	if (inode)
		return inode;

	inode = new_inode(sb);
	if (!inode)
		return NULL;
	if (set(inode, data)) {
		free_inode(inode);
		return NULL;
	}

	/*
	 * The next number that is not in use.  The first inode, the root of
	 * the mount, gets 1, which is what FUSE calls the root; 0 is never
	 * used (it means "no inode"), and neither is a number that wrapped
	 * around to it.
	 */
	do {
		if (++sb->curr_id == 0)
			sb->curr_id = 2;
	} while (find_by_id(sb, sb->curr_id));
	inode->ino = sb->curr_id;

	hash_add(sb->id_table, &inode->id_hash, inode->ino);
	hash_add(sb->fh_table, &inode->fh_hash, hashval);
	inode->i_state = I_NEW;
	DEBUG_V("New Inode(%p:%lu)", inode, inode->ino);
	return inode;
}

/* ---- release ---- */

/* Take an inode out of the tables and free it. */
static void forget_inode(struct hsfs_inode *inode)
{
	hash_del(&inode->id_hash);
	hash_del(&inode->fh_hash);
	free_inode(inode);
}

/* Drop a reference; the last one frees the inode (or lets the fs decide). */
void hsfs_iput(struct hsfs_inode *inode)
{
	if (!inode)
		return;

	if (--inode->i_count != 0)
		return;

	if (inode->sb->sop && inode->sb->sop->drop_inode)
		inode->sb->sop->drop_inode(inode);
	else
		forget_inode(inode);
}
