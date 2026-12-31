/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * This file is part of nfs-fuse, the FUSE implementation of NFS Client.
 *
 * Synchronous NFSv4.0 operations on top of libnfs' raw COMPOUND interface.
 */
#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include <errno.h>
#include <stdio.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <time.h>
#include <unistd.h>

#include <nfsc/libnfs.h>
#include <nfsc/libnfs-raw.h>
#include <nfsc/libnfs-raw-nfs4.h>

#include "hsi_nfs4_rpc.h"

#define NFS4_POLL_MS		100
#define NFS4_CALL_TIMEOUT_S	60
#define NFS4_RETRIES		30	/* for DELAY/GRACE, 200 ms apart */

typedef int (*handler_t)(COMPOUND4res *res, void *priv);

/* One mount per process, so one lock is enough. */
static pthread_mutex_t rpc_lock = PTHREAD_MUTEX_INITIALIZER;

struct sync_call {
	int done;
	int rpc_status;
	int nfs_status;		/* nfsstat4 of the COMPOUND */
	int err;		/* errno from the handler */
	int abandoned;		/* waiter gave up; callback must just free us */
	handler_t handler;
	void *priv;
};

static int status_to_errno(int status)
{
	switch (status) {
	case NFS4_OK:			return 0;
	case NFS4ERR_PERM:		return EPERM;
	case NFS4ERR_NOENT:		return ENOENT;
	case NFS4ERR_IO:		return EIO;
	case NFS4ERR_NXIO:		return ENXIO;
	case NFS4ERR_ACCESS:		return EACCES;
	case NFS4ERR_EXIST:		return EEXIST;
	case NFS4ERR_XDEV:		return EXDEV;
	case NFS4ERR_NOTDIR:		return ENOTDIR;
	case NFS4ERR_ISDIR:		return EISDIR;
	case NFS4ERR_INVAL:		return EINVAL;
	case NFS4ERR_FBIG:		return EFBIG;
	case NFS4ERR_NOSPC:		return ENOSPC;
	case NFS4ERR_ROFS:		return EROFS;
	case NFS4ERR_MLINK:		return EMLINK;
	case NFS4ERR_NAMETOOLONG:	return ENAMETOOLONG;
	case NFS4ERR_NOTEMPTY:		return ENOTEMPTY;
	case NFS4ERR_DQUOT:		return EDQUOT;
	case NFS4ERR_STALE:
	case NFS4ERR_BADHANDLE:
	case NFS4ERR_FHEXPIRED:
	case NFS4ERR_BAD_COOKIE:
	case NFS4ERR_NOT_SAME:		return ESTALE;
	case NFS4ERR_NOTSUPP:
	case NFS4ERR_ATTRNOTSUPP:	return ENOTSUP;
	case NFS4ERR_DELAY:
	case NFS4ERR_GRACE:		return EAGAIN;
	case NFS4ERR_SYMLINK:		return ELOOP;
	case NFS4ERR_BADOWNER:
	case NFS4ERR_BADNAME:
	case NFS4ERR_BADCHAR:		return EINVAL;
	case NFS4ERR_FILE_OPEN:		return EBUSY;
	case NFS4ERR_OPENMODE:		return EBADF;
	case NFS4ERR_LOCKED:		return EAGAIN;
	/* state lost: the open file is dead (the caller decides what to do) */
	case NFS4ERR_STALE_CLIENTID:
	case NFS4ERR_EXPIRED:
	case NFS4ERR_STALE_STATEID:
	case NFS4ERR_BAD_STATEID:
	case NFS4ERR_OLD_STATEID:
	case NFS4ERR_BAD_SEQID:		return EIO;
	default:			return EIO;
	}
}

static void sync_cb(struct rpc_context *rpc _U_, int status,
		    void *command_data, void *private_data)
{
	struct sync_call *c = private_data;
	COMPOUND4res *res = command_data;

	if (c->abandoned) {
		/* The caller (and the handler's data) is gone. */
		free(c);
		return;
	}
	c->rpc_status = status;
	if (status == RPC_STATUS_SUCCESS) {
		c->nfs_status = res->status;
		if (res->status == NFS4_OK && c->handler)
			c->err = c->handler(res, c->priv);
	}
	c->done = 1;
}

static int wait_for_reply(struct rpc_context *rpc, struct sync_call *c)
{
	time_t deadline = time(NULL) + NFS4_CALL_TIMEOUT_S;

	while (!c->done) {
		struct pollfd pfd;
		int revents;

		pfd.fd = rpc_get_fd(rpc);
		pfd.events = rpc_which_events(rpc);
		pfd.revents = 0;
		revents = poll(&pfd, 1, NFS4_POLL_MS) < 0 ? -1 : pfd.revents;

		if (rpc_service(rpc, revents) < 0)
			return EIO;
		if (time(NULL) > deadline)
			return ETIMEDOUT;
	}
	return 0;
}

/*
 * Send @ops, wait for the reply and run @handler on it.  With @retry, DELAY
 * and GRACE are retried here.  Operations that carry an open-owner sequence
 * id do not retry: each attempt consumes a sequence id, so the caller has to
 * rebuild the request.  *@nfs_status gets the nfsstat4 of the COMPOUND, or -1
 * when no reply was received (the outcome is then unknown).
 */
/*
 * The connection is gone (the server restarted, or dropped us).  Connect
 * again; the server may need a few seconds before it listens.  Called with
 * rpc_lock held.
 */
#define NFS4_RECONNECT_S	60
#define NFS4_PORT		2049

static char *server_host;

void h4_set_server(const char *host)
{
	free(server_host);
	server_host = host ? strdup(host) : NULL;
}

static void connect_cb(struct rpc_context *rpc, int status, void *data,
		       void *priv)
{
	int *result = priv;

	(void)rpc;
	(void)data;
	*result = status == RPC_STATUS_SUCCESS ? 1 : -1;
}

/* One attempt to connect to the server; 0, or EIO after @secs seconds. */
static int connect_once(struct rpc_context *rpc, const char *host, int secs)
{
	int result = 0;
	time_t until = time(NULL) + secs;

#ifdef HAVE_RPC_NFS4_COMPOUND_TASK2
	/* Newer libnfs needs to know that this connection speaks NFSv4 (to
	 * receive a READ reply straight into the caller's buffer). */
	if (rpc_connect_port_async(rpc, host, NFS4_PORT, NFS4_PROGRAM, NFS_V4,
				   connect_cb, &result) != 0)
#else
	if (rpc_connect_async(rpc, host, NFS4_PORT, connect_cb, &result) != 0)
#endif
		return EIO;
	while (!result && time(NULL) < until) {
		struct pollfd pfd;
		int revents;

		pfd.fd = rpc_get_fd(rpc);
		pfd.events = rpc_which_events(rpc);
		pfd.revents = 0;
		revents = poll(&pfd, 1, NFS4_POLL_MS) < 0 ? -1 : pfd.revents;
		if (rpc_service(rpc, revents) < 0)
			break;
	}
	return result > 0 ? 0 : EIO;
}

static int reconnect(struct rpc_context *rpc)
{
	time_t deadline = time(NULL) + NFS4_RECONNECT_S;

	if (!server_host)
		return EIO;
	rpc_disconnect(rpc, "reconnecting");
	for (;;) {
		if (connect_once(rpc, server_host, 10) == 0)
			return 0;
		rpc_disconnect(rpc, "connect failed");
		if (time(NULL) >= deadline)
			return EIO;
		usleep(500 * 1000);
	}
}

static __thread int last_state_lost;
static __thread int last_state_status;	/* nfsstat4 that set it */

/* Did the last COMPOUND of this thread fail because the server no longer
 * knows our client ID or open state (restart, expired lease)? */
int h4_state_lost(void)
{
	return last_state_lost;
}

/* ... and was it NFS4ERR_OLD_STATEID (the stateid is older than the server's)? */
int h4_state_old(void)
{
	return last_state_lost && last_state_status == NFS4ERR_OLD_STATEID;
}

static int is_state_error(int nfs_status)
{
	switch (nfs_status) {
	case NFS4ERR_STALE_CLIENTID:
	case NFS4ERR_EXPIRED:
	case NFS4ERR_STALE_STATEID:
	case NFS4ERR_BAD_STATEID:
	case NFS4ERR_OLD_STATEID:
		return 1;
	default:
		return 0;
	}
}

/*
 * A server that restarted refuses ordinary requests with NFS4ERR_GRACE until
 * its grace period (about a lease time, 90 s by default) is over.  Wait for
 * it that long, but never hold the RPC lock while waiting: other requests,
 * the reclaim of open files among them, must go through.
 */
#define NFS4_GRACE_WAIT_S	150

static int is_real_sid(const stateid4 *s)
{
	static const char zero[12];

	return memcmp(s->other, zero, sizeof(zero)) != 0;
}

/* Does the request use a stateid that came from an OPEN? */
static int uses_open_state(const nfs_argop4 *ops, unsigned int n)
{
	for (unsigned int i = 0; i < n; i++) {
		switch (ops[i].argop) {
		case OP_READ:
			if (is_real_sid(&ops[i].nfs_argop4_u.opread.stateid))
				return 1;
			break;
		case OP_WRITE:
			if (is_real_sid(&ops[i].nfs_argop4_u.opwrite.stateid))
				return 1;
			break;
		case OP_SETATTR:
			if (is_real_sid(&ops[i].nfs_argop4_u.opsetattr.stateid))
				return 1;
			break;
		}
	}
	return 0;
}

/* Where the data of a READ goes: libnfs after 5.0.x receives it straight into
 * the caller's buffer instead of returning it in the COMPOUND result. */
static __thread void *read_dest;
static __thread size_t read_dest_len;

/* Queue a COMPOUND; 0 or -1.  The call is rpc_nfs4_compound_async2() in
 * libnfs 5.0.x.  Later versions have rpc_nfs4_compound_task2() (which returns
 * the PDU) and must be given READ and WRITE through the _task calls, with that
 * operation last in the COMPOUND. */
static int queue_compound(struct rpc_context *rpc, rpc_cb cb,
			  COMPOUND4args *args, void *priv, size_t hint)
{
#ifdef HAVE_RPC_NFS4_COMPOUND_TASK2
	unsigned int n = args->argarray.argarray_len;
	nfs_argop4 *last = n ? &args->argarray.argarray_val[n - 1] : NULL;

	if (last && last->argop == OP_READ)
		return rpc_nfs4_read_task(rpc, cb, read_dest, read_dest_len,
					  args, priv) ? 0 : -1;
	if (last && last->argop == OP_WRITE) {
		WRITE4args *w = &last->nfs_argop4_u.opwrite;

		return rpc_nfs4_write_task(rpc, cb, w->data.data_val,
					   w->data.data_len, args, priv)
			? 0 : -1;
	}
	return rpc_nfs4_compound_task2(rpc, cb, args, priv, hint) ? 0 : -1;
#else
	return rpc_nfs4_compound_async2(rpc, cb, args, priv, hint);
#endif
}

static int compound_ex(struct nfs_context *nfs, nfs_argop4 *ops, unsigned int n,
		       handler_t handler, void *priv, int retry,
		       int *nfs_status)
{
	struct rpc_context *rpc = nfs_get_rpc_context(nfs);
	COMPOUND4args args;
	int delays = 0, err = EIO, reconnects = 0;
	time_t grace_end = 0;
	size_t hint = 4096;

	last_state_lost = 0;
	if (nfs_status)
		*nfs_status = -1;
	memset(&args, 0, sizeof(args));
	args.argarray.argarray_len = n;
	args.argarray.argarray_val = ops;

	/* libnfs sizes the request buffer from this hint: a WRITE's payload
	 * must be counted in, or the encoder fails (writes over ~3.5 KB). */
	for (unsigned int i = 0; i < n; i++)
		if (ops[i].argop == OP_WRITE)
			hint += ops[i].nfs_argop4_u.opwrite.data.data_len;

	for (;;) {
		struct sync_call *c = calloc(1, sizeof(*c));
		int again = 0;

		if (!c) {
			err = ENOMEM;
			break;
		}
		c->handler = handler;
		c->priv = priv;

		pthread_mutex_lock(&rpc_lock);
		if (queue_compound(rpc, sync_cb, &args, c, hint) != 0) {
			free(c);
			err = EIO;
		} else if ((err = wait_for_reply(rpc, c)) != 0) {
			/* The reply may still arrive; the callback frees c. */
			c->abandoned = 1;
			if (err == EIO && reconnect(rpc) == 0 &&
			    retry && ++reconnects <= 3)
				again = 1;	/* resend over the new connection */
		} else if (c->rpc_status != RPC_STATUS_SUCCESS) {
			err = c->rpc_status == RPC_STATUS_TIMEOUT ?
				ETIMEDOUT : EIO;
			/* Newer libnfs fails the request when the connection
			 * is gone (instead of rpc_service() returning an
			 * error): connect again and resend. */
			if (err == EIO && retry && ++reconnects <= 3 &&
			    reconnect(rpc) == 0)
				again = 1;
			free(c);
		} else {
			if (nfs_status)
				*nfs_status = c->nfs_status;
			if (is_state_error(c->nfs_status)) {
				last_state_lost = 1;
				last_state_status = c->nfs_status;
			}
			if (retry && c->nfs_status == NFS4ERR_GRACE &&
			    uses_open_state(ops, n)) {
				/* A server in its grace period answers GRACE
				 * to a stateid from before its restart.  Do
				 * not wait: the caller reclaims the open. */
				last_state_lost = 1;
			} else if (retry && c->nfs_status == NFS4ERR_GRACE) {
				if (!grace_end)
					grace_end = time(NULL) +
						    NFS4_GRACE_WAIT_S;
				again = time(NULL) < grace_end;
			} else if (retry && c->nfs_status == NFS4ERR_DELAY) {
				again = ++delays < NFS4_RETRIES;
			}
			if (again)
				err = EAGAIN;
			else
				err = c->nfs_status ?
					status_to_errno(c->nfs_status) : c->err;
			free(c);
		}
		pthread_mutex_unlock(&rpc_lock);
		if (!again)
			break;
		usleep(delays > 0 ? 200 * 1000 : 500 * 1000);
	}
	return err;
}

static int compound(struct nfs_context *nfs, nfs_argop4 *ops, unsigned int n,
		    handler_t handler, void *priv)
{
	return compound_ex(nfs, ops, n, handler, priv, 1, NULL);
}

/* ---- helpers ------------------------------------------------------------ */

static void op_putfh(nfs_argop4 *op, const uint8_t *fh, uint32_t len)
{
	op->argop = OP_PUTFH;
	op->nfs_argop4_u.opputfh.object.nfs_fh4_len = len;
	op->nfs_argop4_u.opputfh.object.nfs_fh4_val = (char *)fh;
}

static void op_getattr(nfs_argop4 *op, const uint32_t bm[2])
{
	op->argop = OP_GETATTR;
	op->nfs_argop4_u.opgetattr.attr_request.bitmap4_len = 2;
	op->nfs_argop4_u.opgetattr.attr_request.bitmap4_val = (uint32_t *)bm;
}

static void set_stateid(stateid4 *to, const struct h4_stateid *sid)
{
	memset(to, 0, sizeof(*to));
	if (sid) {
		to->seqid = sid->seqid;
		memcpy(to->other, sid->other, sizeof(to->other));
	}
}

static nfs_resop4 *res_find(COMPOUND4res *res, int op)
{
	u_int i;

	for (i = 0; i < res->resarray.resarray_len; i++)
		if (res->resarray.resarray_val[i].resop == (nfs_opnum4)op)
			return &res->resarray.resarray_val[i];
	return NULL;
}

void h4_attr_free(struct h4_attr *a)
{
	free(a->vals);
	a->vals = NULL;
	a->vlen = 0;
}

void h4_dirlist_free(struct h4_dirent *list)
{
	while (list) {
		struct h4_dirent *next = list->next;

		free(list->name);
		h4_attr_free(&list->attr);
		free(list);
		list = next;
	}
}

static int copy_fattr(const fattr4 *f, struct h4_attr *out)
{
	u_int i;

	memset(out->mask, 0, sizeof(out->mask));
	for (i = 0; i < f->attrmask.bitmap4_len; i++) {
		if (i < 2)
			out->mask[i] = f->attrmask.bitmap4_val[i];
		else if (f->attrmask.bitmap4_val[i])
			return EIO;
	}
	out->vlen = f->attr_vals.attrlist4_len;
	out->vals = malloc(out->vlen ? out->vlen : 1);
	if (!out->vals)
		return ENOMEM;
	memcpy(out->vals, f->attr_vals.attrlist4_val, out->vlen);
	return 0;
}

/* The GETATTR and, if present, GETFH results of a reply. */
static int h_attr(COMPOUND4res *res, void *priv)
{
	struct h4_attr *out = priv;
	nfs_resop4 *ro = res_find(res, OP_GETATTR);
	int err;

	if (!ro)
		return EIO;
	err = copy_fattr(&ro->nfs_resop4_u.opgetattr.GETATTR4res_u.resok4.obj_attributes,
			 out);
	if (err)
		return err;

	ro = res_find(res, OP_GETFH);
	if (ro) {
		nfs_fh4 *fh = &ro->nfs_resop4_u.opgetfh.GETFH4res_u.resok4.object;

		if (fh->nfs_fh4_len > H4_FHSIZE) {
			h4_attr_free(out);
			return EIO;
		}
		memcpy(out->fh, fh->nfs_fh4_val, fh->nfs_fh4_len);
		out->fhlen = fh->nfs_fh4_len;
	}
	return 0;
}

/* ---- operations --------------------------------------------------------- */

int h4_getattr(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	       const uint32_t bm[2], struct h4_attr *out)
{
	nfs_argop4 op[2];

	memset(out, 0, sizeof(*out));
	op_putfh(&op[0], fh, fhlen);
	op_getattr(&op[1], bm);
	return compound(nfs, op, 2, h_attr, out);
}

int h4_lookup(struct nfs_context *nfs, const uint8_t *dirfh, uint32_t dirfhlen,
	      enum h4_lookup_kind kind, const char *name,
	      const uint32_t bm[2], struct h4_attr *out)
{
	nfs_argop4 op[4];
	unsigned int n = 0;

	memset(out, 0, sizeof(*out));
	op_putfh(&op[n++], dirfh, dirfhlen);
	if (kind == H4_LOOKUP_NAME) {
		op[n].argop = OP_LOOKUP;
		op[n].nfs_argop4_u.oplookup.objname.utf8string_len = strlen(name);
		op[n].nfs_argop4_u.oplookup.objname.utf8string_val = (char *)name;
		n++;
	} else if (kind == H4_LOOKUP_PARENT) {
		op[n++].argop = OP_LOOKUPP;
	}
	op[n++].argop = OP_GETFH;
	op_getattr(&op[n++], bm);
	return compound(nfs, op, n, h_attr, out);
}

static int h_readlink(COMPOUND4res *res, void *priv)
{
	char **link = priv;
	nfs_resop4 *ro = res_find(res, OP_READLINK);
	linktext4 *t;

	if (!ro)
		return EIO;
	t = &ro->nfs_resop4_u.opreadlink.READLINK4res_u.resok4.link;
	*link = strndup(t->utf8string_val, t->utf8string_len);
	return *link ? 0 : ENOMEM;
}

int h4_readlink(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
		char **link)
{
	nfs_argop4 op[2];

	*link = NULL;
	op_putfh(&op[0], fh, fhlen);
	op[1].argop = OP_READLINK;
	return compound(nfs, op, 2, h_readlink, link);
}

struct access_res {
	uint32_t supported, granted;
};

static int h_access(COMPOUND4res *res, void *priv)
{
	struct access_res *r = priv;
	nfs_resop4 *ro = res_find(res, OP_ACCESS);
	ACCESS4resok *ok;

	if (!ro)
		return EIO;
	ok = &ro->nfs_resop4_u.opaccess.ACCESS4res_u.resok4;
	r->supported = ok->supported;
	r->granted = ok->access;
	return 0;
}

int h4_access(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	      uint32_t mask, uint32_t *supported, uint32_t *granted)
{
	struct access_res r = { 0, 0 };
	nfs_argop4 op[2];
	int err;

	op_putfh(&op[0], fh, fhlen);
	op[1].argop = OP_ACCESS;
	op[1].nfs_argop4_u.opaccess.access = mask;
	err = compound(nfs, op, 2, h_access, &r);
	*supported = r.supported;
	*granted = r.granted;
	return err;
}

struct read_res {
	void *buf;
	uint32_t max, n;
	int eof;
};

static int h_read(COMPOUND4res *res, void *priv)
{
	struct read_res *r = priv;
	nfs_resop4 *ro = res_find(res, OP_READ);
	READ4resok *ok;

	if (!ro)
		return EIO;
	ok = &ro->nfs_resop4_u.opread.READ4res_u.resok4;
	r->n = ok->data.data_len < r->max ? ok->data.data_len : r->max;
#ifndef HAVE_RPC_NFS4_COMPOUND_TASK2
	memcpy(r->buf, ok->data.data_val, r->n);
#endif
	r->eof = ok->eof;
	return 0;
}

int h4_read(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	    const struct h4_stateid *sid, uint64_t offset, uint32_t count,
	    void *buf, uint32_t *nread, int *eof)
{
	struct read_res r = { buf, count, 0, 0 };
	nfs_argop4 op[2];
	int err;

	op_putfh(&op[0], fh, fhlen);
	op[1].argop = OP_READ;
	/* No stateid given: the anonymous one, seqid 0 and other all zeros. */
	set_stateid(&op[1].nfs_argop4_u.opread.stateid, sid);
	op[1].nfs_argop4_u.opread.offset = offset;
	op[1].nfs_argop4_u.opread.count = count;
	read_dest = buf;
	read_dest_len = count;
	err = compound(nfs, op, 2, h_read, &r);
	*nread = r.n;
	*eof = r.eof;
	return err;
}

struct dir_res {
	struct h4_dirent *head, *tail;
	uint8_t verf[8];
	int eof;
};

static int h_readdir(COMPOUND4res *res, void *priv)
{
	struct dir_res *d = priv;
	nfs_resop4 *ro = res_find(res, OP_READDIR);
	READDIR4resok *ok;
	entry4 *e;

	if (!ro)
		return EIO;
	ok = &ro->nfs_resop4_u.opreaddir.READDIR4res_u.resok4;
	memcpy(d->verf, ok->cookieverf, sizeof(d->verf));
	d->eof = ok->reply.eof;

	for (e = ok->reply.entries; e; e = e->nextentry) {
		struct h4_dirent *de = calloc(1, sizeof(*de));
		int err;

		if (!de)
			return ENOMEM;
		if (d->tail)
			d->tail->next = de;
		else
			d->head = de;
		d->tail = de;

		de->name = strndup(e->name.utf8string_val,
				   e->name.utf8string_len);
		if (!de->name)
			return ENOMEM;
		de->cookie = e->cookie;
		err = copy_fattr(&e->attrs, &de->attr);
		if (err)
			return err;
	}
	return 0;
}

int h4_readdir(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	       uint64_t cookie, uint8_t verf[8], uint32_t dircount,
	       uint32_t maxcount, const uint32_t bm[2],
	       struct h4_dirent **list, int *eof)
{
	struct dir_res d;
	nfs_argop4 op[2];
	READDIR4args *ra;
	int err;

	memset(&d, 0, sizeof(d));
	*list = NULL;
	op_putfh(&op[0], fh, fhlen);
	op[1].argop = OP_READDIR;
	ra = &op[1].nfs_argop4_u.opreaddir;
	memset(ra, 0, sizeof(*ra));
	ra->cookie = cookie;
	if (cookie)	/* a fresh listing starts with a zero verifier */
		memcpy(ra->cookieverf, verf, sizeof(ra->cookieverf));
	ra->dircount = dircount;
	ra->maxcount = maxcount;
	ra->attr_request.bitmap4_len = 2;
	ra->attr_request.bitmap4_val = (uint32_t *)bm;

	err = compound(nfs, op, 2, h_readdir, &d);
	if (err) {
		h4_dirlist_free(d.head);
		return err;
	}
	memcpy(verf, d.verf, sizeof(d.verf));
	*eof = d.eof;
	*list = d.head;
	return 0;
}

/* ---- namespace changes -------------------------------------------------- */

/*
 * Collects every GETATTR of a reply in order into @slots (and the GETFH, if
 * any, into the first slot).  Which slot is which is decided by the order of
 * the operations the caller sent.
 */
struct multi_res {
	struct h4_attr *slot[3];
	unsigned int n;
};

static int h_multi(COMPOUND4res *res, void *priv)
{
	struct multi_res *m = priv;
	unsigned int k = 0;
	u_int i;
	int err;

	for (i = 0; i < res->resarray.resarray_len; i++) {
		nfs_resop4 *ro = &res->resarray.resarray_val[i];

		if (ro->resop == OP_GETFH && m->slot[0]) {
			nfs_fh4 *fh = &ro->nfs_resop4_u.opgetfh.GETFH4res_u.resok4.object;

			if (fh->nfs_fh4_len > H4_FHSIZE)
				return EIO;
			memcpy(m->slot[0]->fh, fh->nfs_fh4_val, fh->nfs_fh4_len);
			m->slot[0]->fhlen = fh->nfs_fh4_len;
		} else if (ro->resop == OP_GETATTR) {
			if (k < m->n && m->slot[k]) {
				err = copy_fattr(&ro->nfs_resop4_u.opgetattr.GETATTR4res_u.resok4.obj_attributes,
						 m->slot[k]);
				if (err)
					return err;
			}
			k++;
		}
	}
	/* every GETATTR we asked for must have been answered */
	for (i = 0; i < m->n; i++)
		if (m->slot[i] && !m->slot[i]->vals)
			return EIO;
	return 0;
}

static int run_multi(struct nfs_context *nfs, nfs_argop4 *op, unsigned int n,
		     struct h4_attr *a, struct h4_attr *b, struct h4_attr *c,
		     unsigned int nslots)
{
	struct multi_res m = { { a, b, c }, nslots };
	unsigned int i;
	int err;

	for (i = 0; i < nslots; i++)
		if (m.slot[i])
			memset(m.slot[i], 0, sizeof(*m.slot[i]));
	err = compound(nfs, op, n, h_multi, &m);
	if (err)
		for (i = 0; i < nslots; i++)
			if (m.slot[i])
				h4_attr_free(m.slot[i]);
	return err;
}

static void set_name(component4 *c, const char *name)
{
	c->utf8string_len = strlen(name);
	c->utf8string_val = (char *)name;
}

int h4_create(struct nfs_context *nfs, const uint8_t *dirfh, uint32_t dirfhlen,
	      uint32_t type, const char *name, const char *linktext,
	      uint32_t dev1, uint32_t dev2, const struct h4_sattr *sa,
	      const uint32_t bm[2], struct h4_attr *obj, struct h4_attr *dir)
{
	nfs_argop4 op[6];
	CREATE4args *c;
	unsigned int n = 0;

	op_putfh(&op[n++], dirfh, dirfhlen);
	op[n].argop = OP_CREATE;
	c = &op[n].nfs_argop4_u.opcreate;
	memset(c, 0, sizeof(*c));
	c->objtype.type = (nfs_ftype4)type;
	if (type == NF4LNK)
		set_name(&c->objtype.createtype4_u.linkdata, linktext);
	else if (type == NF4BLK || type == NF4CHR) {
		c->objtype.createtype4_u.devdata.specdata1 = dev1;
		c->objtype.createtype4_u.devdata.specdata2 = dev2;
	}
	set_name(&c->objname, name);
	c->createattrs.attrmask.bitmap4_len = 2;
	c->createattrs.attrmask.bitmap4_val = (uint32_t *)sa->mask;
	c->createattrs.attr_vals.attrlist4_len = sa->vlen;
	c->createattrs.attr_vals.attrlist4_val = (char *)sa->vals;
	n++;
	op[n++].argop = OP_GETFH;
	op_getattr(&op[n++], bm);
	op_putfh(&op[n++], dirfh, dirfhlen);
	op_getattr(&op[n++], bm);
	return run_multi(nfs, op, n, obj, dir, NULL, 2);
}

int h4_remove(struct nfs_context *nfs, const uint8_t *dirfh, uint32_t dirfhlen,
	      const char *name, const uint32_t bm[2], struct h4_attr *dir)
{
	nfs_argop4 op[3];

	op_putfh(&op[0], dirfh, dirfhlen);
	op[1].argop = OP_REMOVE;
	set_name(&op[1].nfs_argop4_u.opremove.target, name);
	op_getattr(&op[2], bm);	/* REMOVE leaves the directory current */
	return run_multi(nfs, op, 3, dir, NULL, NULL, 1);
}

int h4_rename(struct nfs_context *nfs, const uint8_t *srcfh, uint32_t srcfhlen,
	      const char *name, const uint8_t *dstfh, uint32_t dstfhlen,
	      const char *newname, const uint32_t bm[2],
	      struct h4_attr *srcdir, struct h4_attr *dstdir)
{
	nfs_argop4 op[7];
	unsigned int n = 0;

	op_putfh(&op[n++], srcfh, srcfhlen);
	op[n++].argop = OP_SAVEFH;
	op_putfh(&op[n++], dstfh, dstfhlen);
	op[n].argop = OP_RENAME;
	set_name(&op[n].nfs_argop4_u.oprename.oldname, name);
	set_name(&op[n].nfs_argop4_u.oprename.newname, newname);
	n++;
	op_getattr(&op[n++], bm);	/* RENAME leaves the target directory current */
	op[n++].argop = OP_RESTOREFH;
	op_getattr(&op[n++], bm);
	/* slot order is the GETATTR order: target directory, then source */
	return run_multi(nfs, op, n, dstdir, srcdir, NULL, 2);
}

int h4_link(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	    const uint8_t *dirfh, uint32_t dirfhlen, const char *name,
	    const uint32_t bm[2], struct h4_attr *file, struct h4_attr *dir)
{
	nfs_argop4 op[7];
	unsigned int n = 0;

	op_putfh(&op[n++], fh, fhlen);
	op[n++].argop = OP_SAVEFH;
	op_putfh(&op[n++], dirfh, dirfhlen);
	op[n].argop = OP_LINK;
	set_name(&op[n].nfs_argop4_u.oplink.newname, name);
	n++;
	op_getattr(&op[n++], bm);	/* the directory */
	op_putfh(&op[n++], fh, fhlen);
	op_getattr(&op[n++], bm);	/* the file: link count and ctime changed */
	return run_multi(nfs, op, n, dir, file, NULL, 2);
}

int h4_setattr_sid(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
		   const struct h4_stateid *sid, const struct h4_sattr *sa,
		   const uint32_t bm[2], struct h4_attr *out)
{
	nfs_argop4 op[3];
	SETATTR4args *a;

	op_putfh(&op[0], fh, fhlen);
	op[1].argop = OP_SETATTR;
	a = &op[1].nfs_argop4_u.opsetattr;
	memset(a, 0, sizeof(*a));
	set_stateid(&a->stateid, sid);		/* NULL: the anonymous stateid */
	a->obj_attributes.attrmask.bitmap4_len = 2;
	a->obj_attributes.attrmask.bitmap4_val = (uint32_t *)sa->mask;
	a->obj_attributes.attr_vals.attrlist4_len = sa->vlen;
	a->obj_attributes.attr_vals.attrlist4_val = (char *)sa->vals;
	op_getattr(&op[2], bm);
	return run_multi(nfs, op, 3, out, NULL, NULL, 1);
}

int h4_setattr(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	       const struct h4_sattr *sa, const uint32_t bm[2],
	       struct h4_attr *out)
{
	return h4_setattr_sid(nfs, fh, fhlen, NULL, sa, bm, out);
}

/* ---- client ID, open-owner and open state ------------------------------- */

#define NFS4_DEFAULT_LEASE	90

static struct {
	pthread_mutex_t lock;		/* also serializes seqid operations */
	pthread_cond_t cond;
	int have_client;
	uint64_t clientid;
	char confirm[8];
	uint32_t lease;
	uint32_t gen;			/* bumped when the client ID is replaced */
	uint32_t owner_gen;		/* bumped when the open-owner is replaced */
	uint32_t seqid;			/* next open-owner sequence id */
	unsigned int nopen;		/* open files of this generation */
	int thread_running, stop;
	pthread_t thread;
	struct nfs_context *nfs;
	unsigned int counter;
} st = { .lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER };

uint32_t h4_client_gen(void)
{
	uint32_t g;

	pthread_mutex_lock(&st.lock);
	g = st.gen;
	pthread_mutex_unlock(&st.lock);
	return g;
}

/*
 * Does an error leave the open-owner sequence id unused?  RFC 7530 section
 * 9.1.7: the id is used by every reply except these.  (DELAY and GRACE are
 * replies like any other: the server has already looked at the sequence id.)
 */
static int seqid_unused(int nfs_status)
{
	switch (nfs_status) {
	case NFS4ERR_STALE_CLIENTID:
	case NFS4ERR_STALE_STATEID:
	case NFS4ERR_BAD_STATEID:
	case NFS4ERR_BAD_SEQID:
	case NFS4ERR_BADZDR:
	case NFS4ERR_RESOURCE:
	case NFS4ERR_NOFILEHANDLE:
	case NFS4ERR_MOVED:
		return 1;
	default:
		return 0;
	}
}

/* Account for one seqid-carrying call, with st.lock held. */
static void seqid_done(int nfs_status)
{
	if (nfs_status < 0) {
		/* no reply: the server may or may not have used it.  The only
		 * safe way on is a new open-owner (seqid 0 again). */
		st.owner_gen++;
		st.seqid = 0;
	} else if (nfs_status == NFS4ERR_BAD_SEQID) {
		st.owner_gen++;
		st.seqid = 0;
	} else if (!seqid_unused(nfs_status)) {
		st.seqid++;
	}
}

static int h_setclientid(COMPOUND4res *res, void *priv)
{
	nfs_resop4 *ro = res_find(res, OP_SETCLIENTID);
	SETCLIENTID4resok *ok;

	if (!ro)
		return EIO;
	ok = &ro->nfs_resop4_u.opsetclientid.SETCLIENTID4res_u.resok4;
	st.clientid = ok->clientid;
	memcpy(st.confirm, ok->setclientid_confirm, sizeof(st.confirm));
	(void)priv;
	return 0;
}

static int h_lease(COMPOUND4res *res, void *priv)
{
	struct h4_attr tmp;
	uint32_t *lease = priv;
	int err = h_attr(res, &tmp);

	if (err)
		return err;
	if (tmp.vlen >= 4) {
		uint32_t v;

		memcpy(&v, tmp.vals, 4);
		*lease = ntohl(v);
	}
	h4_attr_free(&tmp);
	return 0;
}

/* Establish a client ID, with st.lock held.  @fh is any file handle of the
 * mount, used to read the lease time. */
static int client_setup(struct nfs_context *nfs, const uint8_t *fh,
			uint32_t fhlen)
{
	static const uint32_t bm_lease[2] = { 1U << 10, 0 };
	char host[64] = "";
	static char idstr[160];		/* the same string for the whole life of the
					 * process: that is what lets a restarted
					 * server match our reclaims to us */
	struct timespec ts;
	nfs_argop4 op[2];
	SETCLIENTID4args *a;
	uint32_t lease = 0;
	struct h4_attr dummy;
	int err;

	clock_gettime(CLOCK_REALTIME, &ts);
	if (!idstr[0]) {
		gethostname(host, sizeof(host) - 1);
		snprintf(idstr, sizeof(idstr), "nfs-fuse/%s/%d/%ld.%09ld/%u",
			 host, (int)getpid(), (long)ts.tv_sec, ts.tv_nsec,
			 st.counter++);
	}

	memset(op, 0, sizeof(op));
	op[0].argop = OP_SETCLIENTID;
	a = &op[0].nfs_argop4_u.opsetclientid;
	memcpy(a->client.verifier, &ts.tv_nsec, 4);
	memcpy(a->client.verifier + 4, &ts.tv_sec, 4);
	a->client.id.id_len = strlen(idstr);
	a->client.id.id_val = idstr;
	/* no callback path: the server will not offer delegations */
	a->callback.cb_program = 0;
	a->callback.cb_location.r_netid = "tcp";
	a->callback.cb_location.r_addr = "0.0.0.0.0.0";
	a->callback_ident = 0;
	err = compound(nfs, op, 1, h_setclientid, NULL);
	if (err)
		return err;

	memset(op, 0, sizeof(op));
	op[0].argop = OP_SETCLIENTID_CONFIRM;
	op[0].nfs_argop4_u.opsetclientid_confirm.clientid = st.clientid;
	memcpy(op[0].nfs_argop4_u.opsetclientid_confirm.setclientid_confirm,
	       st.confirm, sizeof(st.confirm));
	err = compound(nfs, op, 1, NULL, NULL);
	if (err)
		return err;

	lease = NFS4_DEFAULT_LEASE;
	op_putfh(&op[0], fh, fhlen);
	op_getattr(&op[1], bm_lease);
	if (compound(nfs, op, 2, h_lease, &lease))
		lease = NFS4_DEFAULT_LEASE;
	(void)dummy;
	st.lease = lease < 4 ? 4 : lease;
	st.have_client = 1;
	st.owner_gen++;
	st.seqid = 0;
	st.nopen = 0;
	return 0;
}

/* The client ID is gone (expired, or the server restarted): every stateid we
 * hold is dead.  New opens set up a new one. */
static void client_lost(void)
{
	if (st.have_client)
		st.gen++;
	st.have_client = 0;
	st.nopen = 0;
}

static void *renew_thread(void *arg)
{
	(void)arg;
	pthread_mutex_lock(&st.lock);
	while (!st.stop) {
		struct timespec until;
		int wait = (int)(st.lease / 2);

		clock_gettime(CLOCK_REALTIME, &until);
		until.tv_sec += wait < 2 ? 2 : wait;
		pthread_cond_timedwait(&st.cond, &st.lock, &until);
		if (st.stop)
			break;
		if (st.have_client && st.nopen > 0) {
			nfs_argop4 op[1];
			struct nfs_context *nfs = st.nfs;
			uint64_t cid = st.clientid;
			uint32_t gen = st.gen;
			int status = 0;

			memset(op, 0, sizeof(op));
			op[0].argop = OP_RENEW;
			op[0].nfs_argop4_u.oprenew.clientid = cid;
			pthread_mutex_unlock(&st.lock);
			compound_ex(nfs, op, 1, NULL, NULL, 1, &status);
			pthread_mutex_lock(&st.lock);
			if (gen == st.gen &&
			    (status == NFS4ERR_EXPIRED ||
			     status == NFS4ERR_STALE_CLIENTID))
				client_lost();
		}
	}
	pthread_mutex_unlock(&st.lock);
	return NULL;
}

void h4_state_shutdown(void)
{
	pthread_mutex_lock(&st.lock);
	st.stop = 1;
	pthread_cond_broadcast(&st.cond);
	if (st.thread_running) {
		pthread_mutex_unlock(&st.lock);
		pthread_join(st.thread, NULL);
		pthread_mutex_lock(&st.lock);
		st.thread_running = 0;
	}
	st.stop = 0;
	st.have_client = 0;
	st.nopen = 0;
	pthread_mutex_unlock(&st.lock);
}

static void start_renewer(struct nfs_context *nfs)
{
	st.nfs = nfs;
	if (!st.thread_running &&
	    pthread_create(&st.thread, NULL, renew_thread, NULL) == 0)
		st.thread_running = 1;
}

/* ---- OPEN, OPEN_CONFIRM, CLOSE ----------------------------------------- */

/*
 * DELAY and GRACE for a call that carries a sequence id (and so cannot be
 * retried inside compound_ex): wait, without st.lock, and say whether to try
 * again.  Called with st.lock held.
 */
static int retry_wait(int status, int *delays, time_t *grace_end)
{
	if (status == NFS4ERR_GRACE) {
		if (!*grace_end)
			*grace_end = time(NULL) + NFS4_GRACE_WAIT_S;
		if (time(NULL) >= *grace_end)
			return 0;
	} else if (status == NFS4ERR_DELAY) {
		if (++*delays >= NFS4_RETRIES)
			return 0;
	} else {
		return 0;
	}
	pthread_mutex_unlock(&st.lock);
	usleep(500 * 1000);
	pthread_mutex_lock(&st.lock);
	return 1;
}

struct open_priv {
	struct multi_res m;
	struct h4_open_res *res;
	uint32_t rflags;
};

static int h_open(COMPOUND4res *res, void *priv)
{
	struct open_priv *p = priv;
	nfs_resop4 *ro = res_find(res, OP_OPEN);
	OPEN4resok *ok;
	int err = h_multi(res, &p->m);

	if (err)
		return err;
	if (!ro)
		return EIO;
	ok = &ro->nfs_resop4_u.opopen.OPEN4res_u.resok4;
	p->res->sid.seqid = ok->stateid.seqid;
	memcpy(p->res->sid.other, ok->stateid.other, sizeof(p->res->sid.other));
	p->rflags = ok->rflags;
	return 0;
}

static int h_confirm(COMPOUND4res *res, void *priv)
{
	struct h4_stateid *sid = priv;
	nfs_resop4 *ro = res_find(res, OP_OPEN_CONFIRM);
	stateid4 *s;

	if (!ro)
		return EIO;
	s = &ro->nfs_resop4_u.opopen_confirm.OPEN_CONFIRM4res_u.resok4.open_stateid;
	sid->seqid = s->seqid;
	memcpy(sid->other, s->other, sizeof(sid->other));
	return 0;
}

static void set_owner(open_owner4 *o, char *buf, size_t size)
{
	int n = snprintf(buf, size, "nfs-fuse-owner/%d/%u/%u", (int)getpid(),
			 st.gen, st.owner_gen);

	o->clientid = st.clientid;
	o->owner.owner_len = (u_int)n;
	o->owner.owner_val = buf;
}

/* with st.lock held */
static int open_confirm(struct nfs_context *nfs, const uint8_t *fh,
			uint32_t fhlen, struct h4_stateid *sid)
{
	nfs_argop4 op[2];
	OPEN_CONFIRM4args *a;
	int err, status;

	memset(op, 0, sizeof(op));
	op_putfh(&op[0], fh, fhlen);
	op[1].argop = OP_OPEN_CONFIRM;
	a = &op[1].nfs_argop4_u.opopen_confirm;
	set_stateid(&a->open_stateid, sid);
	a->seqid = st.seqid;
	err = compound_ex(nfs, op, 2, h_confirm, sid, 0, &status);
	seqid_done(status);
	if (!err)
		return 0;
	return err == EAGAIN ? EIO : err;
}

int h4_open(struct nfs_context *nfs, const uint8_t *dirfh, uint32_t dirfhlen,
	    const char *name, uint32_t access, enum h4_create_mode create,
	    const struct h4_sattr *sa, const uint32_t bm[2],
	    struct h4_open_res *res)
{
	int attempt, err = EIO;
	int reset_done = 0, delays = 0;
	time_t grace_end = 0;

	memset(res, 0, sizeof(*res));
	pthread_mutex_lock(&st.lock);
	for (attempt = 0; attempt < 1000; attempt++) {
		char ownbuf[64];
		nfs_argop4 op[6];
		OPEN4args *a;
		struct open_priv p;
		unsigned int n = 0;
		int status;

		if (!st.have_client) {
			err = client_setup(nfs, dirfh, dirfhlen);
			if (err)
				break;
		}
		memset(op, 0, sizeof(op));
		memset(&p, 0, sizeof(p));
		op_putfh(&op[n++], dirfh, dirfhlen);
		op[n].argop = OP_OPEN;
		a = &op[n].nfs_argop4_u.opopen;
		a->seqid = st.seqid;
		a->share_access = access;
		a->share_deny = 0;
		set_owner(&a->owner, ownbuf, sizeof(ownbuf));
		if (create == H4_NOCREATE) {
			a->openhow.opentype = OPEN4_NOCREATE;
		} else {
			createhow4 *how = &a->openhow.openflag4_u.how;

			a->openhow.opentype = OPEN4_CREATE;
			how->mode = create == H4_CREATE_GUARDED ? GUARDED4 : UNCHECKED4;
			how->createhow4_u.createattrs.attrmask.bitmap4_len = 2;
			how->createhow4_u.createattrs.attrmask.bitmap4_val = (uint32_t *)sa->mask;
			how->createhow4_u.createattrs.attr_vals.attrlist4_len = sa->vlen;
			how->createhow4_u.createattrs.attr_vals.attrlist4_val = (char *)sa->vals;
		}
		a->claim.claim = CLAIM_NULL;
		set_name(&a->claim.open_claim4_u.file, name);
		n++;
		op[n++].argop = OP_GETFH;
		op_getattr(&op[n++], bm);
		if (create != H4_NOCREATE) {
			op_putfh(&op[n++], dirfh, dirfhlen);
			op_getattr(&op[n++], bm);
		}
		p.m.slot[0] = &res->obj;
		p.m.slot[1] = create != H4_NOCREATE ? &res->dir : NULL;
		p.m.n = create != H4_NOCREATE ? 2 : 1;
		p.res = res;

		memset(&res->obj, 0, sizeof(res->obj));
		memset(&res->dir, 0, sizeof(res->dir));
		err = compound_ex(nfs, op, n, h_open, &p, 0, &status);
		seqid_done(status);
		if (err) {
			h4_attr_free(&res->obj);
			h4_attr_free(&res->dir);
		}

		if (retry_wait(status, &delays, &grace_end))
			continue;
		if ((status == NFS4ERR_STALE_CLIENTID ||
		     status == NFS4ERR_EXPIRED) && !reset_done) {
			client_lost();
			reset_done = 1;
			continue;
		}
		if (status == NFS4ERR_BAD_SEQID && !reset_done) {
			reset_done = 1;
			continue;	/* seqid_done() started a new open-owner */
		}
		if (err)
			break;

		res->gen = st.gen;
		st.nopen++;
		if (p.rflags & 0x2 /* OPEN4_RESULT_CONFIRM */) {
			err = open_confirm(nfs, res->obj.fh, res->obj.fhlen,
					   &res->sid);
			if (err) {
				st.nopen--;
				h4_attr_free(&res->obj);
				h4_attr_free(&res->dir);
				break;
			}
		}
		start_renewer(nfs);
		break;
	}
	pthread_mutex_unlock(&st.lock);
	return err;
}

static int h_reopen(COMPOUND4res *res, void *priv)
{
	struct open_priv *p = priv;
	nfs_resop4 *ro = res_find(res, OP_OPEN);
	OPEN4resok *ok;

	if (!ro)
		return EIO;
	ok = &ro->nfs_resop4_u.opopen.OPEN4res_u.resok4;
	p->res->sid.seqid = ok->stateid.seqid;
	memcpy(p->res->sid.other, ok->stateid.other, sizeof(p->res->sid.other));
	p->rflags = ok->rflags;
	return 0;
}

/*
 * Get open state for the file @fh again after the server forgot it: a new
 * client ID if needed, then OPEN with CLAIM_PREVIOUS, which a server that has
 * just restarted accepts during its grace period.  ENOTRECOVERABLE: the
 * server does not allow the reclaim (grace is over, or it never knew us); the
 * caller then opens the file by name.
 */
int h4_reclaim(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	       uint32_t access, struct h4_open_res *res)
{
	int attempt, err = EIO, reset_done = 0, delays = 0;
	time_t grace_end = 0;

	memset(res, 0, sizeof(*res));
	pthread_mutex_lock(&st.lock);
	for (attempt = 0; attempt < 1000; attempt++) {
		char ownbuf[64];
		nfs_argop4 op[2];
		OPEN4args *a;
		struct open_priv p;
		int status;

		if (!st.have_client) {
			err = client_setup(nfs, fh, fhlen);
			if (err)
				break;
		}
		memset(op, 0, sizeof(op));
		memset(&p, 0, sizeof(p));
		op_putfh(&op[0], fh, fhlen);
		op[1].argop = OP_OPEN;
		a = &op[1].nfs_argop4_u.opopen;
		a->seqid = st.seqid;
		a->share_access = access;
		a->share_deny = 0;
		set_owner(&a->owner, ownbuf, sizeof(ownbuf));
		a->openhow.opentype = OPEN4_NOCREATE;
		a->claim.claim = CLAIM_PREVIOUS;
		a->claim.open_claim4_u.delegate_type = OPEN_DELEGATE_NONE;
		p.res = res;

		err = compound_ex(nfs, op, 2, h_reopen, &p, 0, &status);
		seqid_done(status);
		if (retry_wait(status, &delays, &grace_end))
			continue;
		if ((status == NFS4ERR_STALE_CLIENTID ||
		     status == NFS4ERR_EXPIRED) && !reset_done) {
			client_lost();
			reset_done = 1;
			continue;
		}
		if (status == NFS4ERR_BAD_SEQID && !reset_done) {
			reset_done = 1;
			continue;
		}
		if (status == NFS4ERR_NO_GRACE ||
		    status == NFS4ERR_RECLAIM_BAD ||
		    status == NFS4ERR_RECLAIM_CONFLICT ||
		    status == NFS4ERR_NOTSUPP ||
		    status == NFS4ERR_GRACE ||
		    status == NFS4ERR_EXPIRED ||
		    status == NFS4ERR_STALE_CLIENTID) {
			err = ENOTRECOVERABLE;
			break;
		}
		if (err)
			break;

		res->gen = st.gen;
		st.nopen++;
		if (p.rflags & 0x2 /* OPEN4_RESULT_CONFIRM */) {
			err = open_confirm(nfs, fh, fhlen, &res->sid);
			if (err) {
				st.nopen--;
				break;
			}
		}
		start_renewer(nfs);
		break;
	}
	pthread_mutex_unlock(&st.lock);
	return err;
}

int h4_close(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	     const struct h4_stateid *sid, uint32_t gen)
{
	int attempt, err = 0, delays = 0;
	time_t grace_end = 0;

	pthread_mutex_lock(&st.lock);
	if (gen != st.gen || !st.have_client) {
		pthread_mutex_unlock(&st.lock);
		return 0;		/* the state is gone with the client ID */
	}
	if (st.nopen)
		st.nopen--;
	for (attempt = 0; attempt < 1000; attempt++) {
		nfs_argop4 op[2];
		CLOSE4args *a;
		int status;

		memset(op, 0, sizeof(op));
		op_putfh(&op[0], fh, fhlen);
		op[1].argop = OP_CLOSE;
		a = &op[1].nfs_argop4_u.opclose;
		a->seqid = st.seqid;
		set_stateid(&a->open_stateid, sid);
		err = compound_ex(nfs, op, 2, NULL, NULL, 0, &status);
		seqid_done(status);
		if (gen != st.gen)
			break;		/* the client ID was replaced meanwhile */
		if (retry_wait(status, &delays, &grace_end))
			continue;
		break;
	}
	pthread_mutex_unlock(&st.lock);
	return err;
}

/* ---- WRITE ---------------------------------------------------------------- */

struct write_priv {
	struct multi_res m;
	uint32_t count;
	int committed;
	uint8_t verf[H4_VERF_SIZE];
};

static int h_write(COMPOUND4res *res, void *priv)
{
	struct write_priv *p = priv;
	nfs_resop4 *ro = res_find(res, OP_WRITE);
	int err = h_multi(res, &p->m);
	const WRITE4resok *ok;

	if (err)
		return err;
	if (!ro)
		return EIO;
	ok = &ro->nfs_resop4_u.opwrite.WRITE4res_u.resok4;
	p->count = ok->count;
	p->committed = ok->committed;
	memcpy(p->verf, ok->writeverf, sizeof(p->verf));
	return 0;
}

int h4_write(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	     const struct h4_stateid *sid, uint64_t offset, const void *data,
	     uint32_t len, int stable, const uint32_t bm[2], uint32_t *written,
	     int *committed, uint8_t verf[H4_VERF_SIZE], struct h4_attr *post)
{
	nfs_argop4 op[3];
	WRITE4args *a;
	struct write_priv p;
	int err;

	memset(op, 0, sizeof(op));
	memset(&p, 0, sizeof(p));
	memset(post, 0, sizeof(*post));
	op_putfh(&op[0], fh, fhlen);
	op[1].argop = OP_WRITE;
	a = &op[1].nfs_argop4_u.opwrite;
	set_stateid(&a->stateid, sid);
	a->offset = offset;
	a->stable = stable == H4_UNSTABLE ? UNSTABLE4 : FILE_SYNC4;
	a->data.data_len = len;
	a->data.data_val = (char *)data;
	op_getattr(&op[2], bm);
	p.m.slot[0] = post;
	p.m.n = 1;
#ifdef HAVE_RPC_NFS4_COMPOUND_TASK2
	/* WRITE has to be the last operation: GETATTR goes in a COMPOUND of
	 * its own, after the WRITE is done. */
	p.m.slot[0] = NULL;
	p.m.n = 0;
	err = compound(nfs, op, 2, h_write, &p);
	if (!err) {
		struct multi_res m = { .n = 1 };

		m.slot[0] = post;
		/* The data is written: the attributes are a bonus (the server
		 * may be busy, for instance just after a restart). */
		if (compound(nfs, (nfs_argop4[]){ op[0], op[2] }, 2,
			     h_multi, &m)) {
			h4_attr_free(post);
			memset(post, 0, sizeof(*post));
		}
	}
#else
	err = compound(nfs, op, 3, h_write, &p);
#endif
	if (err) {
		h4_attr_free(post);
		*written = 0;
		return err;
	}
	*written = p.count;
	*committed = p.committed == FILE_SYNC4 ? H4_FILE_SYNC :
		     p.committed == DATA_SYNC4 ? H4_FILE_SYNC : H4_UNSTABLE;
	if (verf)
		memcpy(verf, p.verf, H4_VERF_SIZE);
	return 0;
}

/* ---- COMMIT --------------------------------------------------------------- */

struct commit_priv {
	uint8_t verf[H4_VERF_SIZE];
};

static int h_commit(COMPOUND4res *res, void *priv)
{
	struct commit_priv *p = priv;
	nfs_resop4 *ro = res_find(res, OP_COMMIT);

	if (!ro)
		return EIO;
	memcpy(p->verf, ro->nfs_resop4_u.opcommit.COMMIT4res_u.resok4.writeverf,
	       sizeof(p->verf));
	return 0;
}

int h4_commit(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	      uint8_t verf[H4_VERF_SIZE])
{
	nfs_argop4 op[2];
	struct commit_priv p;
	int err;

	memset(op, 0, sizeof(op));
	memset(&p, 0, sizeof(p));
	op_putfh(&op[0], fh, fhlen);
	op[1].argop = OP_COMMIT;
	op[1].nfs_argop4_u.opcommit.offset = 0;
	op[1].nfs_argop4_u.opcommit.count = 0;	/* 0: to the end of the file */
	err = compound(nfs, op, 2, h_commit, &p);
	if (err)
		return err;
	memcpy(verf, p.verf, H4_VERF_SIZE);
	return 0;
}

/*
 * Connect and find the file handle of @export: PUTROOTFH, LOOKUP of each path
 * component, GETFH, GETATTR.  Uses nothing but the public libnfs API, so any
 * libnfs 5.0.2 or later will do.
 */
int h4_mount(struct nfs_context *nfs, const char *host, const char *export,
	     const uint32_t bm[2], struct h4_attr *out)
{
	struct rpc_context *rpc = nfs_get_rpc_context(nfs);
	char *path = strdup(export), *save = NULL, *comp;
	nfs_argop4 *op;
	unsigned int n = 0, max = 3;
	int err;

	memset(out, 0, sizeof(*out));
	if (!path)
		return ENOMEM;
	for (const char *p = path; *p; p++)
		if (*p == '/')
			max++;
	op = calloc(max + 1, sizeof(*op));
	if (!op) {
		free(path);
		return ENOMEM;
	}
	err = connect_once(rpc, host, 30);
	if (err) {
		rpc_disconnect(rpc, "connect failed");
		goto out;
	}
	op[n++].argop = OP_PUTROOTFH;
	for (comp = strtok_r(path, "/", &save); comp;
	     comp = strtok_r(NULL, "/", &save)) {
		if (!strcmp(comp, "."))
			continue;
		if (!strcmp(comp, "..")) {
			op[n++].argop = OP_LOOKUPP;
			continue;
		}
		op[n].argop = OP_LOOKUP;
		op[n].nfs_argop4_u.oplookup.objname.utf8string_len = strlen(comp);
		op[n].nfs_argop4_u.oplookup.objname.utf8string_val = comp;
		n++;
	}
	op[n++].argop = OP_GETFH;
	op_getattr(&op[n++], bm);
	err = compound(nfs, op, n, h_attr, out);
out:
	free(op);
	free(path);
	return err;
}
