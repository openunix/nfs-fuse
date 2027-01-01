/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Telling the kernel that what it caches of a file is out of date.
 *
 * The NFS code finds out that another client changed a file (see
 * nfs_refresh_inode()) in the middle of a request.  The kernel must not be
 * told from there: fuse_lowlevel_notify_inval_inode() waits for the pages of
 * the inode, which a request on the same inode may hold (a deadlock).  So the
 * inode numbers are queued, and a thread of its own sends the notifications.
 */
#include <hsx_fuse.h>
#include <pthread.h>
#include <errno.h>
#include <stdlib.h>
#include "log.h"

struct inval_ent {
	struct inval_ent *next;
	uint64_t ino;
};

static struct {
	pthread_mutex_t lock;
	pthread_cond_t cond;
	pthread_t thread;
	struct inval_ent *head, **tail;
	struct fuse_session *se;
	int running;
	int stop;
} iv = {
	.lock = PTHREAD_MUTEX_INITIALIZER,
	.cond = PTHREAD_COND_INITIALIZER,
	.tail = &iv.head,
};

/* The hsfs_super->invalidate hook. */
static void hsx_inval_queue(struct hsfs_super *sb _U_, uint64_t ino)
{
	struct inval_ent *e, *q;

	e = malloc(sizeof(*e));
	if (!e)
		return;	/* the cache is then dropped by its timeout */
	e->next = NULL;
	e->ino = ino;

	pthread_mutex_lock(&iv.lock);
	for (q = iv.head; q; q = q->next) {
		if (q->ino == ino) {	/* already waiting */
			pthread_mutex_unlock(&iv.lock);
			free(e);
			return;
		}
	}
	*iv.tail = e;
	iv.tail = &e->next;
	pthread_cond_signal(&iv.cond);
	pthread_mutex_unlock(&iv.lock);
}

static void *hsx_inval_thread(void *arg _U_)
{
	pthread_mutex_lock(&iv.lock);
	for (;;) {
		struct inval_ent *e = iv.head;
		int err;

		if (!e) {
			if (iv.stop)
				break;
			pthread_cond_wait(&iv.cond, &iv.lock);
			continue;
		}
		iv.head = e->next;
		if (!iv.head)
			iv.tail = &iv.head;
		pthread_mutex_unlock(&iv.lock);

		/* offset 0, length 0: all the data (and the attributes) */
		err = fuse_lowlevel_notify_inval_inode(iv.se, e->ino, 0, 0);
		DEBUG("invalidate inode %llu: %d", (unsigned long long)e->ino,
		      err);
		(void)err;
		free(e);

		pthread_mutex_lock(&iv.lock);
	}
	pthread_mutex_unlock(&iv.lock);
	return NULL;
}

/* Start sending notifications of @se for @sb.  Returns 0 or an errno. */
int hsx_inval_start(struct hsfs_super *sb, struct fuse_session *se)
{
	int err;

	iv.se = se;
	iv.stop = 0;
	err = pthread_create(&iv.thread, NULL, hsx_inval_thread, NULL);
	if (err)
		return err;	/* nothing is invalidated, timeouts remain */
	iv.running = 1;
	sb->invalidate = hsx_inval_queue;
	return 0;
}

/* Stop the thread: before the session is destroyed. */
void hsx_inval_stop(struct hsfs_super *sb)
{
	sb->invalidate = NULL;
	if (!iv.running)
		return;
	pthread_mutex_lock(&iv.lock);
	iv.stop = 1;
	pthread_cond_signal(&iv.cond);
	pthread_mutex_unlock(&iv.lock);
	pthread_join(iv.thread, NULL);
	iv.running = 0;
}
