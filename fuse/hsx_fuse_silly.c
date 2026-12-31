/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Silly rename, for NFSv3 and NFSv4 alike.
 *
 * A file that is unlinked (or overwritten by rename) while some process still
 * has it open must stay usable: the server would delete it and every later
 * request on the open file would fail with ESTALE.  So the file is renamed to
 * a hidden name, ".nfs<inode><counter>", in the same directory, and removed at
 * the last close.  Until then it reports st_nlink 0.  The NFS client of Linux
 * does the same.
 *
 * Only this mount's own opens are known.  The hidden file stays behind if the
 * daemon dies before the last close.
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include <hsx_fuse.h>

static pthread_mutex_t silly_lock = PTHREAD_MUTEX_INITIALIZER;
static int nr_open;		/* open files of the whole mount; silly_lock */
static unsigned int silly_seq;	/* silly_lock */

void hsx_silly_open(struct hsfs_inode *inode)
{
	pthread_mutex_lock(&silly_lock);
	inode->i_opens++;
	nr_open++;
	pthread_mutex_unlock(&silly_lock);
}

static void drop_dir(struct hsfs_inode *dir)
{
	if (!hsx_fuse_ref_dec(dir, 1))
		hsfs_iput(dir);
}

static void silly_remove(struct hsfs_inode *dir, char *name)
{
	int err = HSFS_NOP(dir->sb, unlink, dir, name);

	if (err && err != ENOENT)
		WARNING("cannot remove %s: %s", name, strerror(err));
	free(name);
	drop_dir(dir);
}

void hsx_silly_release(struct hsfs_inode *inode)
{
	struct hsfs_inode *dir = NULL;
	char *name = NULL;

	pthread_mutex_lock(&silly_lock);
	inode->i_opens--;
	nr_open--;
	if (inode->i_opens == 0 && inode->silly_name) {
		dir = inode->silly_dir;
		name = inode->silly_name;
		inode->silly_dir = NULL;
		inode->silly_name = NULL;
	}
	pthread_mutex_unlock(&silly_lock);
	if (name)
		silly_remove(dir, name);
}

/*
 * A look-up for a decision.  An inode that the kernel does not know (no
 * lookup count) cannot be open: free it again, or it would never be.
 */
static void put_temp(struct hsfs_inode *inode)
{
	if (inode && !inode->private && !inode->i_opens)
		hsfs_iput(inode);
}

/* Is the file or directory under @name in @dir open here, and not hidden yet? */
static int busy_lookup(struct hsfs_inode *dir, const char *name,
		       struct hsfs_inode **inode, int *is_dir)
{
	int busy, any;

	*inode = NULL;
	pthread_mutex_lock(&silly_lock);
	any = nr_open > 0;
	pthread_mutex_unlock(&silly_lock);
	if (!any)
		return 0;
	if (HSFS_NOP(dir->sb, lookup, dir, inode, name) || !*inode) {
		*inode = NULL;
		return 0;	/* let the real call report the error */
	}
	pthread_mutex_lock(&silly_lock);
	*is_dir = S_ISDIR((*inode)->i_mode);
	busy = (*inode)->i_opens > 0 && !(*inode)->silly_name &&
	       !(*inode)->i_gone;
	pthread_mutex_unlock(&silly_lock);
	return busy;
}

/* Rename @name of @dir, the file @inode, to its hidden name. */
static int silly_away(struct hsfs_inode *dir, const char *name,
		      struct hsfs_inode *inode)
{
	char *hidden;
	int err, last;

	pthread_mutex_lock(&silly_lock);
	if (!silly_seq)
		silly_seq = (unsigned int)time(NULL) ^ ((unsigned int)getpid() << 16);
	err = asprintf(&hidden, ".nfs%016llx%08x",
		       (unsigned long long)inode->ino, ++silly_seq);
	pthread_mutex_unlock(&silly_lock);
	if (err < 0)
		return ENOMEM;

	err = HSFS_NOP(dir->sb, rename, dir, name, dir, hidden);
	if (err) {
		free(hidden);
		return err;
	}
	hsx_fuse_ref_inc(dir, 1);	/* keep the directory for the removal */
	pthread_mutex_lock(&silly_lock);
	last = inode->i_opens == 0 || inode->silly_name;
	if (!last) {
		inode->silly_dir = dir;
		inode->silly_name = hidden;
	}
	pthread_mutex_unlock(&silly_lock);
	if (last)		/* closed while we were renaming */
		silly_remove(dir, hidden);
	return 0;
}

/* Put a file back under @name (the rename that replaced it failed). */
static void silly_undo(struct hsfs_inode *dir, const char *name,
		       struct hsfs_inode *inode)
{
	struct hsfs_inode *hdir;
	char *hidden;

	pthread_mutex_lock(&silly_lock);
	hdir = inode->silly_dir;
	hidden = inode->silly_name;
	inode->silly_dir = NULL;
	inode->silly_name = NULL;
	pthread_mutex_unlock(&silly_lock);
	if (!hidden)
		return;
	HSFS_NOP(dir->sb, rename, hdir, hidden, dir, name);
	free(hidden);
	drop_dir(hdir);
}

int hsx_silly_unlink(struct hsfs_inode *parent, const char *name)
{
	struct hsfs_inode *victim;
	int err, is_dir;

	if (busy_lookup(parent, name, &victim, &is_dir) && !is_dir) {
		err = silly_away(parent, name, victim);
		put_temp(victim);
		return err;
	}
	put_temp(victim);
	return HSFS_NOP(parent->sb, unlink, parent, name);
}

int hsx_silly_rename(struct hsfs_inode *parent, const char *name,
		     struct hsfs_inode *newparent, const char *newname)
{
	struct hsfs_inode *victim, *src = NULL;
	int err, hidden = 0, is_dir, busy;

	busy = busy_lookup(newparent, newname, &victim, &is_dir);
	if (busy && is_dir) {	/* a directory cannot be kept: remember it is gone */
		err = HSFS_NOP(parent->sb, rename, parent, name, newparent,
			       newname);
		if (!err)
			victim->i_gone = 1;
		put_temp(victim);
		return err;
	}
	if (busy) {
		/* the same file under two names: rename does nothing */
		if (!HSFS_NOP(parent->sb, lookup, parent, &src, name) &&
		    src == victim) {
			put_temp(victim);
			return HSFS_NOP(parent->sb, rename, parent, name,
					newparent, newname);
		}
		put_temp(src);
		hidden = !silly_away(newparent, newname, victim);
	}
	err = HSFS_NOP(parent->sb, rename, parent, name, newparent, newname);
	if (err && hidden)
		silly_undo(newparent, newname, victim);
	put_temp(victim);
	return err;
}

int hsx_silly_rmdir(struct hsfs_inode *parent, const char *name)
{
	struct hsfs_inode *victim;
	int err, is_dir, busy;

	busy = busy_lookup(parent, name, &victim, &is_dir);
	err = HSFS_NOP(parent->sb, rmdir, parent, name);
	if (!err && busy && is_dir)
		victim->i_gone = 1;
	put_temp(victim);
	return err;
}
