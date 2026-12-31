/*
 * This file is part of nfs-fuse, the FUSE implementation of NFS Client.
 *
 * Synchronous NFSv4.0 operations on top of libnfs' raw COMPOUND interface.
 */
#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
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

/* Send @ops, wait for the reply and run @handler on it. */
static int compound(struct nfs_context *nfs, nfs_argop4 *ops, unsigned int n,
		    handler_t handler, void *priv)
{
	struct rpc_context *rpc = nfs_get_rpc_context(nfs);
	COMPOUND4args args;
	int tries, err = EIO;

	memset(&args, 0, sizeof(args));
	args.argarray.argarray_len = n;
	args.argarray.argarray_val = ops;

	pthread_mutex_lock(&rpc_lock);
	for (tries = 0; tries < NFS4_RETRIES; tries++) {
		struct sync_call *c = calloc(1, sizeof(*c));

		if (!c) {
			err = ENOMEM;
			break;
		}
		c->handler = handler;
		c->priv = priv;

		if (rpc_nfs4_compound_async2(rpc, sync_cb, &args, c, 0) != 0) {
			free(c);
			err = EIO;
			break;
		}
		err = wait_for_reply(rpc, c);
		if (err) {
			/* The reply may still arrive; the callback frees c. */
			c->abandoned = 1;
			break;
		}
		if (c->rpc_status != RPC_STATUS_SUCCESS) {
			err = c->rpc_status == RPC_STATUS_TIMEOUT ?
				ETIMEDOUT : EIO;
			free(c);
			break;
		}
		if (c->nfs_status == NFS4ERR_DELAY ||
		    c->nfs_status == NFS4ERR_GRACE) {
			err = EAGAIN;
			free(c);
			usleep(200 * 1000);
			continue;
		}
		err = c->nfs_status ? status_to_errno(c->nfs_status) : c->err;
		free(c);
		break;
	}
	pthread_mutex_unlock(&rpc_lock);
	return err;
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
	memcpy(r->buf, ok->data.data_val, r->n);
	r->eof = ok->eof;
	return 0;
}

int h4_read(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	    uint64_t offset, uint32_t count, void *buf, uint32_t *nread,
	    int *eof)
{
	struct read_res r = { buf, count, 0, 0 };
	nfs_argop4 op[2];
	int err;

	op_putfh(&op[0], fh, fhlen);
	op[1].argop = OP_READ;
	/* Anonymous stateid: seqid 0, other all zeros. */
	memset(&op[1].nfs_argop4_u.opread.stateid, 0, sizeof(stateid4));
	op[1].nfs_argop4_u.opread.offset = offset;
	op[1].nfs_argop4_u.opread.count = count;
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

int h4_setattr(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	       const struct h4_sattr *sa, const uint32_t bm[2],
	       struct h4_attr *out)
{
	nfs_argop4 op[3];
	SETATTR4args *a;

	op_putfh(&op[0], fh, fhlen);
	op[1].argop = OP_SETATTR;
	a = &op[1].nfs_argop4_u.opsetattr;
	memset(a, 0, sizeof(*a));		/* the anonymous stateid */
	a->obj_attributes.attrmask.bitmap4_len = 2;
	a->obj_attributes.attrmask.bitmap4_val = (uint32_t *)sa->mask;
	a->obj_attributes.attr_vals.attrlist4_len = sa->vlen;
	a->obj_attributes.attr_vals.attrlist4_val = (char *)sa->vals;
	op_getattr(&op[2], bm);
	return run_multi(nfs, op, 3, out, NULL, NULL, 1);
}
