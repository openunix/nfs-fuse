/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * NFSv3 over libnfs: transport, see include/hsfs_nfs3_rpc.h.
 */
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "config.h"
#include "hsfs.h"
#include "hsfs_nfs3_rpc.h"
#include "log.h"

#define H3_POLL_MS		100
#define H3_RECONNECT_S		60
#define H3_MAX_JUKEBOX		5
#define H3_MAX_REPLY		(64U * 1024 * 1024)

struct h3_conn {
	struct rpc_context *rpc;
	pthread_mutex_t lock;	/* one request in flight, libnfs is not thread safe */
	char *host;
	int port, program, version, timeo_ds;
	int retrans;		/* resends after a timeout, see hsi_nfs3_conn_set_retrans() */
};

struct sync_call {
	int done, abandoned, rpc_status, err;
	void *res;
	struct h3_rep *rep;
	int (*hook)(void *res, void *priv);
	void *hook_priv;
	uint32_t (*resproc)(ZDR *, void *);
};

/* Where the data of a READ goes (libnfs after 5.0.x receives it itself) */
static __thread void *read_dest;
static __thread size_t read_dest_len;

/* ---- queue functions, one per procedure ------------------------------- */

#ifdef HAVE_RPC_NFS3_TASK
# define Q(name, ...)	(rpc_nfs3_##name##_task(__VA_ARGS__) ? 0 : -1)
#else
# define Q(name, ...)	rpc_nfs3_##name##_async(__VA_ARGS__)
#endif

#ifdef HAVE_RPC_NFS3_TASK
# define MQ(name, ...)	(rpc_mount3_##name##_task(__VA_ARGS__) ? 0 : -1)
#else
# define MQ(name, ...)	rpc_mount3_##name##_async(__VA_ARGS__)
#endif

#define QFN(name, T) \
static int q_##name(struct rpc_context *r, rpc_cb cb, void *a, void *p) \
{ return Q(name, r, cb, (struct T *)a, p); }

QFN(getattr, GETATTR3args)
QFN(setattr, SETATTR3args)
QFN(lookup, LOOKUP3args)
QFN(access, ACCESS3args)
QFN(readlink, READLINK3args)
QFN(write, WRITE3args)
QFN(create, CREATE3args)
QFN(mkdir, MKDIR3args)
QFN(symlink, SYMLINK3args)
QFN(mknod, MKNOD3args)
QFN(remove, REMOVE3args)
QFN(rmdir, RMDIR3args)
QFN(rename, RENAME3args)
QFN(link, LINK3args)
QFN(readdir, READDIR3args)
QFN(readdirplus, READDIRPLUS3args)
QFN(fsstat, FSSTAT3args)
QFN(fsinfo, FSINFO3args)
QFN(pathconf, PATHCONF3args)
QFN(commit, COMMIT3args)

static int q_read(struct rpc_context *r, rpc_cb cb, void *a, void *p)
{
#ifdef HAVE_RPC_NFS3_TASK
	return rpc_nfs3_read_task(r, cb, read_dest, read_dest_len,
				  (struct READ3args *)a, p) ? 0 : -1;
#else
	return rpc_nfs3_read_async(r, cb, (struct READ3args *)a, p);
#endif
}

#define Z(t)	((uint32_t (*)(ZDR *, void *))zdr_##t)

static const struct h3proc {
	int (*queue)(struct rpc_context *, rpc_cb, void *, void *);
	uint32_t (*resproc)(ZDR *, void *);
	size_t ressize;
} procs[] = {
	[NFS3_GETATTR]	= { q_getattr, Z(GETATTR3res), sizeof(GETATTR3res) },
	[NFS3_SETATTR]	= { q_setattr, Z(SETATTR3res), sizeof(SETATTR3res) },
	[NFS3_LOOKUP]	= { q_lookup, Z(LOOKUP3res), sizeof(LOOKUP3res) },
	[NFS3_ACCESS]	= { q_access, Z(ACCESS3res), sizeof(ACCESS3res) },
	[NFS3_READLINK]	= { q_readlink, Z(READLINK3res), sizeof(READLINK3res) },
	[NFS3_READ]	= { q_read, Z(READ3res), sizeof(READ3res) },
	[NFS3_WRITE]	= { q_write, Z(WRITE3res), sizeof(WRITE3res) },
	[NFS3_CREATE]	= { q_create, Z(CREATE3res), sizeof(CREATE3res) },
	[NFS3_MKDIR]	= { q_mkdir, Z(MKDIR3res), sizeof(MKDIR3res) },
	[NFS3_SYMLINK]	= { q_symlink, Z(SYMLINK3res), sizeof(SYMLINK3res) },
	[NFS3_MKNOD]	= { q_mknod, Z(MKNOD3res), sizeof(MKNOD3res) },
	[NFS3_REMOVE]	= { q_remove, Z(REMOVE3res), sizeof(REMOVE3res) },
	[NFS3_RMDIR]	= { q_rmdir, Z(RMDIR3res), sizeof(RMDIR3res) },
	[NFS3_RENAME]	= { q_rename, Z(RENAME3res), sizeof(RENAME3res) },
	[NFS3_LINK]	= { q_link, Z(LINK3res), sizeof(LINK3res) },
	[NFS3_READDIR]	= { q_readdir, Z(READDIR3res), sizeof(READDIR3res) },
	[NFS3_READDIRPLUS] = { q_readdirplus, Z(READDIRPLUS3res), sizeof(READDIRPLUS3res) },
	[NFS3_FSSTAT]	= { q_fsstat, Z(FSSTAT3res), sizeof(FSSTAT3res) },
	[NFS3_FSINFO]	= { q_fsinfo, Z(FSINFO3res), sizeof(FSINFO3res) },
	[NFS3_PATHCONF]	= { q_pathconf, Z(PATHCONF3res), sizeof(PATHCONF3res) },
	[NFS3_COMMIT]	= { q_commit, Z(COMMIT3res), sizeof(COMMIT3res) },
};

/* ---- connection ------------------------------------------------------- */

static void conn_cb(struct rpc_context *rpc, int status, void *data, void *priv)
{
	(void)rpc; (void)data;
	*(int *)priv = status == RPC_STATUS_SUCCESS ? 1 : -1;
}

static int wait_flag(struct rpc_context *rpc, int *flag, int secs)
{
	time_t until = time(NULL) + secs;

	while (!*flag && time(NULL) < until) {
		struct pollfd pfd;
		int revents;

		pfd.fd = rpc_get_fd(rpc);
		pfd.events = rpc_which_events(rpc);
		pfd.revents = 0;
		revents = poll(&pfd, 1, H3_POLL_MS) < 0 ? -1 : pfd.revents;
		if (rpc_service(rpc, revents) < 0)
			break;
	}
	return *flag > 0 ? 0 : EIO;
}

static int connect_once(struct h3_conn *c)
{
	int result = 0, ret;

	if (c->port)
		ret = rpc_connect_port_async(c->rpc, c->host, c->port,
					     c->program, c->version,
					     conn_cb, &result);
	else
		ret = rpc_connect_program_async(c->rpc, c->host, c->program,
						c->version, conn_cb, &result);
	if (ret != 0)
		return EIO;
	return wait_flag(c->rpc, &result, 10);
}

static int conn_reconnect(struct h3_conn *c)
{
	time_t deadline = time(NULL) + H3_RECONNECT_S;

	for (;;) {
		rpc_disconnect(c->rpc, "reconnect");
		if (connect_once(c) == 0)
			return 0;
		if (time(NULL) >= deadline)
			return EIO;
		usleep(500 * 1000);
	}
}

int hsi_nfs3_conn_open(struct h3_conn **cp, const char *host, int port,
		       int program, int version, int timeo_ds)
{
	struct h3_conn *c = calloc(1, sizeof(*c));
	int err;

	if (!c)
		return ENOMEM;
	pthread_mutex_init(&c->lock, NULL);
	c->host = strdup(host);
	c->port = port;
	c->program = program;
	c->version = version;
	c->timeo_ds = timeo_ds > 0 ? timeo_ds : 600;
	c->rpc = rpc_init_context();
	if (!c->host || !c->rpc) {
		err = ENOMEM;
		goto fail;
	}
	rpc_set_uid(c->rpc, getuid());
	rpc_set_gid(c->rpc, getgid());
	err = connect_once(c);
	if (err)
		goto fail;
	*cp = c;
	return 0;
fail:
	hsi_nfs3_conn_close(c);
	return err;
}

/* The number of times a request is sent again when no reply came within timeo. */
void hsi_nfs3_conn_set_retrans(struct h3_conn *c, int retrans)
{
	if (c)
		c->retrans = retrans > 0 ? retrans : 0;
}

void hsi_nfs3_conn_close(struct h3_conn *c)
{
	if (!c)
		return;
	if (c->rpc) {
		rpc_disconnect(c->rpc, "close");
		rpc_destroy_context(c->rpc);
	}
	free(c->host);
	free(c);
}

/* ---- synchronous call ------------------------------------------------- */

static void sync_cb(struct rpc_context *rpc, int status, void *data, void *priv)
{
	struct sync_call *c = priv;

	(void)rpc;
	if (c->abandoned) {
		free(c);
		return;
	}
	c->rpc_status = status;
	if (status == RPC_STATUS_SUCCESS) {
		if (c->hook) {
			c->err = c->hook(data, c->hook_priv);
		} else if (c->resproc) {
			/* Copy the reply: encode it, decode it into memory of the caller */
			uint32_t size = 4096;
			char *buf = NULL;
			ZDR z;

			for (;;) {
				char *nb = realloc(buf, size);

				if (!nb) {
					c->err = ENOMEM;
					break;
				}
				buf = nb;
				zdrmem_create(&z, buf, size, ZDR_ENCODE);
				if (c->resproc(&z, data))
					break;
				zdr_destroy(&z);
				if (size >= H3_MAX_REPLY) {
					c->err = EIO;
					break;
				}
				size *= 2;
			}
			if (!c->err) {
				uint32_t len = zdr_getpos(&z);

				zdr_destroy(&z);
				/* libnfs decodes strings and opaques in place: the
				 * buffer belongs to the reply from now on */
				zdrmem_create(&c->rep->z, buf, len, ZDR_DECODE);
				c->rep->buf = buf;
				if (!c->resproc(&c->rep->z, c->res)) {
					zdr_destroy(&c->rep->z);
					free(buf);
					c->rep->buf = NULL;
					c->err = EIO;
				}
			} else {
				free(buf);
			}
		}
	}
	c->done = 1;
}

void hsi_nfs3_rep_free(struct h3_rep *rep)
{
	if (rep) {
		zdr_destroy(&rep->z);
		free(rep->buf);
		rep->buf = NULL;
	}
}

/*
 * Test hook: NFS_FUSE_TEST_TIMEOUTS names a file with a number; while it is
 * above zero each request is sent but its wait ends at once as if the reply
 * had not come in time (the number is counted down).
 */
static int test_timeout(void)
{
	const char *path = getenv("NFS_FUSE_TEST_TIMEOUTS");
	static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
	int n = 0, hit = 0;
	FILE *f;

	if (!path)
		return 0;
	pthread_mutex_lock(&m);
	if ((f = fopen(path, "r"))) {
		if (fscanf(f, "%d", &n) != 1)
			n = 0;
		fclose(f);
	}
	if (n > 0 && (f = fopen(path, "w"))) {
		fprintf(f, "%d\n", n - 1);
		fclose(f);
		hit = 1;
	}
	pthread_mutex_unlock(&m);
	return hit;
}

static int wait_reply(struct h3_conn *c, struct sync_call *sc)
{
	time_t deadline = time(NULL) + c->timeo_ds / 10 + 1;

	if (test_timeout())
		return ETIMEDOUT;

	while (!sc->done) {
		struct pollfd pfd;
		int revents;

		pfd.fd = rpc_get_fd(c->rpc);
		pfd.events = rpc_which_events(c->rpc);
		pfd.revents = 0;
		revents = poll(&pfd, 1, H3_POLL_MS) < 0 ? -1 : pfd.revents;
		if (rpc_service(c->rpc, revents) < 0)
			return EIO;
		if (time(NULL) > deadline)
			return ETIMEDOUT;
	}
	return 0;
}

/*
 * Queue, wait, reconnect and resend when the connection is gone.  The caller
 * sets up @sc (copy-out or hook); on 0 the reply was handled.
 */
static int call_on(struct h3_conn *c,
		   int (*queue)(struct rpc_context *, rpc_cb, void *, void *),
		   void *args, struct sync_call *tmpl, int *nfsstat)
{
	int reconnects = 0, jukebox = 0, timeouts = 0, err;

	for (;;) {
		struct sync_call *sc = malloc(sizeof(*sc));
		int again = 0;

		if (!sc)
			return ENOMEM;
		*sc = *tmpl;
		sc->done = sc->abandoned = sc->rpc_status = sc->err = 0;

		pthread_mutex_lock(&c->lock);
		if (queue(c->rpc, sync_cb, args, sc) != 0) {
			free(sc);
			err = EIO;
			if (++reconnects <= 3 && conn_reconnect(c) == 0)
				again = 1;
		} else if ((err = wait_reply(c, sc)) != 0) {
			sc->abandoned = 1;	/* the callback frees it */
			if (err == EIO && ++reconnects <= 3 &&
			    conn_reconnect(c) == 0)
				again = 1;
			/* no reply in time: send it again, at most "retrans" times */
			else if (err == ETIMEDOUT && ++timeouts <= c->retrans &&
				 conn_reconnect(c) == 0)
				again = 1;
		} else if (sc->rpc_status != RPC_STATUS_SUCCESS) {
			err = sc->rpc_status == RPC_STATUS_TIMEOUT ?
				ETIMEDOUT : EIO;
			if (err == EIO && ++reconnects <= 3 &&
			    conn_reconnect(c) == 0)
				again = 1;
			else if (err == ETIMEDOUT && ++timeouts <= c->retrans &&
				 conn_reconnect(c) == 0)
				again = 1;
			free(sc);
		} else {
			err = sc->err;
			if (nfsstat && tmpl->res)
				*nfsstat = *(int *)tmpl->res;	/* status is first */
			if (!err && !tmpl->hook && tmpl->res &&
			    *(int *)tmpl->res == NFS3ERR_JUKEBOX &&
			    ++jukebox < H3_MAX_JUKEBOX) {
				hsi_nfs3_rep_free(tmpl->rep);
				again = 1;
			}
			free(sc);
		}
		pthread_mutex_unlock(&c->lock);
		if (!again)
			return err;
		if (jukebox)
			sleep(1);
	}
}

int hsi_nfs3_call(struct hsfs_super *sb, int proc, void *args, void *res,
		  struct h3_rep *rep)
{
	struct sync_call t;

	if (proc < 0 || proc >= (int)(sizeof(procs) / sizeof(procs[0])) ||
	    !procs[proc].queue)
		return EINVAL;
	memset(&t, 0, sizeof(t));
	memset(rep, 0, sizeof(*rep));
	memset(res, 0, procs[proc].ressize);
	t.res = res;
	t.rep = rep;
	t.resproc = procs[proc].resproc;
	return call_on(sb->conn, procs[proc].queue, args, &t, NULL);
}

#ifdef HAVE_RPC_NFSACL3
static int q_getacl(struct rpc_context *r, rpc_cb cb, void *a, void *p)
{
	return rpc_nfsacl3_getacl_task(r, cb, a, p) ? 0 : -1;
}

static int q_setacl(struct rpc_context *r, rpc_cb cb, void *a, void *p)
{
	return rpc_nfsacl3_setacl_task(r, cb, a, p) ? 0 : -1;
}

int hsi_nfs3_acl_call(struct hsfs_super *sb, int proc, void *args, void *res,
		      struct h3_rep *rep)
{
	struct sync_call t;

	if (!sb->acl_conn)
		return ENOTSUP;
	memset(&t, 0, sizeof(t));
	memset(rep, 0, sizeof(*rep));
	t.res = res;
	t.rep = rep;
	if (proc == NFSACL3_GETACL) {
		memset(res, 0, sizeof(GETACL3res));
		t.resproc = Z(GETACL3res);
		return call_on(sb->acl_conn, q_getacl, args, &t, NULL);
	}
	memset(res, 0, sizeof(SETACL3res));
	t.resproc = Z(SETACL3res);
	return call_on(sb->acl_conn, q_setacl, args, &t, NULL);
}
#endif

/* ---- READ: the data is received into the caller's buffer -------------- */

struct read_hook {
	void *buf;
	uint32_t max, n;
	int eof, status;
};

static int read_hook_fn(void *data, void *priv)
{
	struct read_hook *h = priv;
	READ3res *r = data;

	h->status = r->status;
	if (r->status != NFS3_OK)
		return 0;
	h->n = r->READ3res_u.resok.data.data_len;
	if (h->n > h->max)
		h->n = h->max;
#ifndef HAVE_RPC_NFS3_TASK
	memcpy(h->buf, r->READ3res_u.resok.data.data_val, h->n);
#endif
	h->eof = r->READ3res_u.resok.eof;
	return 0;
}

int hsi_nfs3_call_read(struct hsfs_super *sb, struct READ3args *args,
		       void *buf, uint32_t *count, int *eof, int *nfsstat)
{
	struct read_hook h = { buf, args->count, 0, 0, 0 };
	struct sync_call t;
	int err;

	memset(&t, 0, sizeof(t));
	t.hook = read_hook_fn;
	t.hook_priv = &h;
	read_dest = buf;
	read_dest_len = args->count;
	err = call_on(sb->conn, q_read, args, &t, NULL);
	*count = h.n;
	*eof = h.eof;
	*nfsstat = h.status;
	return err;
}

/* ---- MOUNT protocol --------------------------------------------------- */

struct mnt_out {
	int done, status, err;
	uint8_t *fh;
	uint32_t fhlen;
};

static void mnt_cb(struct rpc_context *rpc, int status, void *data, void *priv)
{
	struct mnt_out *o = priv;
	struct mountres3 *r = data;

	(void)rpc;
	if (status != RPC_STATUS_SUCCESS) {
		o->err = EIO;
	} else {
		o->status = r->fhs_status;
		if (r->fhs_status == MNT3_OK) {
			fhandle3 *f = &r->mountres3_u.mountinfo.fhandle;

			o->fh = malloc(f->fhandle3_len);
			if (!o->fh) {
				o->err = ENOMEM;
			} else {
				memcpy(o->fh, f->fhandle3_val, f->fhandle3_len);
				o->fhlen = f->fhandle3_len;
			}
		}
	}
	o->done = 1;
}

static void umnt_cb(struct rpc_context *rpc, int status, void *data, void *priv)
{
	(void)rpc; (void)status; (void)data;
	*(int *)priv = 1;
}

int hsi_nfs3_mnt(const char *host, int port, int timeo_ds, const char *dirpath,
		 uint8_t **fh, uint32_t *fhlen, int *status)
{
	struct h3_conn *c;
	struct mnt_out o = { 0 };
	int err;

	err = hsi_nfs3_conn_open(&c, host, port, MOUNT_PROGRAM, 3, timeo_ds);
	if (err)
		return err;
	if (MQ(mnt, c->rpc, mnt_cb, (char *)dirpath, &o) != 0) {
		err = EIO;
	} else {
		err = wait_flag(c->rpc, &o.done, c->timeo_ds / 10 + 1);
		if (!err)
			err = o.err;
	}
	hsi_nfs3_conn_close(c);
	if (!err) {
		*status = o.status;
		*fh = o.fh;
		*fhlen = o.fhlen;
	} else {
		free(o.fh);
	}
	return err;
}

void hsi_nfs3_umnt(const char *host, int port, int timeo_ds,
		   const char *dirpath)
{
	struct h3_conn *c;
	int done = 0;

	if (hsi_nfs3_conn_open(&c, host, port, MOUNT_PROGRAM, 3, timeo_ds))
		return;
	if (MQ(umnt, c->rpc, umnt_cb, (char *)dirpath, &done) == 0)
		wait_flag(c->rpc, &done, 5);
	hsi_nfs3_conn_close(c);
}

int hsi_nfs3_conn_null(struct h3_conn *c)
{
	int done = 0;
	int ret;

#ifdef HAVE_RPC_NFS3_TASK
	ret = rpc_nfs3_null_task(c->rpc, conn_cb, &done) ? 0 : -1;
#else
	ret = rpc_nfs3_null_async(c->rpc, conn_cb, &done);
#endif
	if (ret != 0)
		return EIO;
	return wait_flag(c->rpc, &done, c->timeo_ds / 10 + 1);
}
