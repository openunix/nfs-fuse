/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * This file is part of nfs-fuse, the FUSE implementation of NFS Client.
 *
 * NFSv4.0 operations, handle based (PUTFH + operation) so that they map
 * directly onto the FUSE low-level API instead of libnfs' path based API.
 *
 * Reads use the anonymous stateid, so no OPEN state is held on the server
 * yet; real OPEN/CLOSE is needed once writes are added.
 */
#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pthread.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysmacros.h>

#include "hsfs.h"
#include "hsfs_nfs.h"
#include "hsfs_nfs_ops.h"
#include "hsi_nfs4.h"
#include "hsi_nfs4_rpc.h"
#include <hsfs/err.h>

static void refresh_from(struct hsfs_inode *inode, struct h4_attr *raw);
static void note_name(struct hsfs_inode *child, struct hsfs_inode *parent,
		      const char *name);

#define NFS4_NFS(sb)	((struct nfs_context *)(sb)->private)

/* Attribute numbers (RFC 7530 section 5.8) as bits of the two bitmap words. */
#define W0(n)	(1U << (n))
#define W1(n)	(1U << ((n) - 32))

static const uint32_t bm_attr[2] = {
	W0(1) | W0(3) | W0(4) | W0(8) | W0(20),		/* type change size fsid fileid */
	W1(33) | W1(35) | W1(36) | W1(37) | W1(41) |	/* mode numlinks owner group rawdev */
	W1(45) | W1(47) | W1(52) | W1(53),		/* space_used atime ctime mtime */
};
static const uint32_t bm_dirent[2] = { W0(1) | W0(20), 0 };
static const uint32_t bm_dirent_plus[2] = {
	W0(1) | W0(3) | W0(4) | W0(8) | W0(19) | W0(20),	/* + filehandle */
	W1(33) | W1(35) | W1(36) | W1(37) | W1(41) |
	W1(45) | W1(47) | W1(52) | W1(53),
};
static const uint32_t bm_fsstat[2] = {
	W0(21) | W0(22) | W0(23) | W0(29),		/* files_* maxname */
	W1(42) | W1(43) | W1(44),			/* space_* */
};

struct nfs4_attrs {
	struct nfs_fattr fattr;
	struct nfs_fh fh;
	int have_fh;
	uint64_t files_avail, files_free, files_total;
	uint64_t space_avail, space_free, space_total;
	uint32_t maxname;
};

/* ---- XDR reading ------------------------------------------------------- */

struct rd {
	const uint8_t *p;
	size_t n;
	int err;
};

static uint32_t rd32(struct rd *r)
{
	uint32_t v;

	if (r->n < 4) {
		r->err = 1;
		return 0;
	}
	memcpy(&v, r->p, 4);
	r->p += 4;
	r->n -= 4;
	return ntohl(v);
}

static uint64_t rd64(struct rd *r)
{
	uint64_t hi = rd32(r);

	return (hi << 32) | rd32(r);
}

static const uint8_t *rdopaque(struct rd *r, uint32_t *len)
{
	const uint8_t *p = r->p;
	uint32_t l = rd32(r);
	size_t padded = ((size_t)l + 3) & ~(size_t)3;

	if (r->err || r->n < padded) {
		r->err = 1;
		return NULL;
	}
	r->p += padded;
	r->n -= padded;
	*len = l;
	return p + 4;
}

/* Owner/group are "uid", "uid@domain" or "name@domain". */
static uint32_t name2id(const uint8_t *s, uint32_t len, int group)
{
	char buf[256], tmp[1024];
	char *end;
	unsigned long v;

	if (len == 0 || len >= sizeof(buf))
		return 65534;
	memcpy(buf, s, len);
	buf[len] = '\0';

	v = strtoul(buf, &end, 10);
	if (*end == '\0' || (*end == '@' && end != buf))
		return (uint32_t)v;
	if ((end = strchr(buf, '@')))
		*end = '\0';
	if (group) {
		struct group g, *gp;

		if (getgrnam_r(buf, &g, tmp, sizeof(tmp), &gp) == 0 && gp)
			return gp->gr_gid;
	} else {
		struct passwd p, *pp;

		if (getpwnam_r(buf, &p, tmp, sizeof(tmp), &pp) == 0 && pp)
			return pp->pw_uid;
	}
	return 65534;
}

/* nfs_ftype4 (RFC 7530) */
enum { NF4REG = 1, NF4DIR, NF4BLK, NF4CHR, NF4LNK, NF4SOCK, NF4FIFO };

static mode_t nf4_to_fmt(uint32_t type)
{
	switch (type) {
	case NF4REG:	return S_IFREG;
	case NF4DIR:	return S_IFDIR;
	case NF4BLK:	return S_IFBLK;
	case NF4CHR:	return S_IFCHR;
	case NF4LNK:	return S_IFLNK;
	case NF4SOCK:	return S_IFSOCK;
	case NF4FIFO:	return S_IFIFO;
	default:	return 0;
	}
}

/* ---- XDR writing (CREATE / SETATTR attribute lists) ---------------------- */

struct wr {
	struct h4_sattr *sa;
	int err;
};

static void w32(struct wr *w, uint32_t v)
{
	uint32_t n = htonl(v);

	if (w->sa->vlen + 4 > sizeof(w->sa->vals)) {
		w->err = ENAMETOOLONG;
		return;
	}
	memcpy(w->sa->vals + w->sa->vlen, &n, 4);
	w->sa->vlen += 4;
}

static void w64(struct wr *w, uint64_t v)
{
	w32(w, (uint32_t)(v >> 32));
	w32(w, (uint32_t)v);
}

/* owner and owner_group: the numeric id as a string, which servers that map
 * names accept only with idmapping disabled (the common AUTH_SYS setup). */
static void wid(struct wr *w, uint32_t id)
{
	char buf[16];
	size_t len = (size_t)snprintf(buf, sizeof(buf), "%u", id);
	size_t padded = (len + 3) & ~(size_t)3;

	w32(w, (uint32_t)len);
	if (w->sa->vlen + padded > sizeof(w->sa->vals)) {
		w->err = ENAMETOOLONG;
		return;
	}
	memset(w->sa->vals + w->sa->vlen, 0, padded);
	memcpy(w->sa->vals + w->sa->vlen, buf, len);
	w->sa->vlen += padded;
}

/* time_access_set / time_modify_set: server time, or a client time */
static void wsettime(struct wr *w, int server_time, const struct timespec *t)
{
	if (server_time) {
		w32(w, 0);			/* SET_TO_SERVER_TIME4 */
		return;
	}
	w32(w, 1);				/* SET_TO_CLIENT_TIME4 */
	w64(w, (uint64_t)(int64_t)t->tv_sec);
	w32(w, (uint32_t)t->tv_nsec);
}

/*
 * Build the attribute list for the attributes in @iattr->valid.  Values are
 * written in ascending attribute number: size 4, mode 33, owner 36,
 * owner_group 37, time_access_set 48, time_modify_set 54.
 */
static int encode_sattr(struct h4_sattr *sa, const struct hsfs_iattr *at)
{
	struct wr w = { sa, 0 };

	memset(sa, 0, sizeof(*sa));
	if (S_ISSETSIZE(at->valid)) {
		sa->mask[0] |= W0(4);
		w64(&w, (uint64_t)at->size);
	}
	if (S_ISSETMODE(at->valid)) {
		sa->mask[1] |= W1(33);
		w32(&w, at->mode & 07777);
	}
	if (S_ISSETUID(at->valid)) {
		sa->mask[1] |= W1(36);
		wid(&w, at->uid);
	}
	if (S_ISSETGID(at->valid)) {
		sa->mask[1] |= W1(37);
		wid(&w, at->gid);
	}
	/*
	 * hsx_fuse_stat2iattr() sets HSFS_ATTR_ATIME for any explicit time and
	 * adds HSFS_ATTR_ATIME_SET unless the caller asked for "now" (UTIME_NOW).
	 */
	if (at->valid & HSFS_ATTR_ATIME) {
		sa->mask[1] |= W1(48);
		wsettime(&w, !S_ISSETATIME(at->valid), &at->atime);
	}
	if (at->valid & HSFS_ATTR_MTIME) {
		sa->mask[1] |= W1(54);
		wsettime(&w, !S_ISSETMTIME(at->valid), &at->mtime);
	}
	return w.err;
}

/* CREATE only needs the mode */
/* New objects belong to the user who asked for them, not to the single
 * credential all our requests are sent with.  In a directory with the setgid
 * bit the group is the directory's: leave it to the server then. */
static void caller_owner(struct hsfs_iattr *at, const struct hsfs_inode *parent)
{
	at->valid |= HSFS_ATTR_UID;
	at->uid = hsfs_caller.uid;
	if (!(parent->i_mode & S_ISGID)) {
		at->valid |= HSFS_ATTR_GID;
		at->gid = hsfs_caller.gid;
	}
}

static int encode_mode(struct h4_sattr *sa, mode_t mode,
		       const struct hsfs_inode *parent)
{
	struct hsfs_iattr at;

	memset(&at, 0, sizeof(at));
	at.valid = HSFS_ATTR_MODE;
	at.mode = mode;
	caller_owner(&at, parent);
	return encode_sattr(sa, &at);
}

static void rd_time(struct rd *r, struct timespec *t)
{
	t->tv_sec = (int64_t)rd64(r);
	t->tv_nsec = rd32(r);
}

/*
 * Decode a fattr4 whose attributes are those set in the mask.  Attributes are
 * encoded in ascending attribute number, so walk the bitmap in order.  A file
 * handle returned with the attributes (GETFH or the filehandle attribute) is
 * taken over too.  Returns 0 or a positive errno.
 */
static int decode_attrs(const struct h4_attr *in, struct nfs4_attrs *a)
{
	struct rd r = { in->vals, in->vlen, 0 };
	struct nfs_fattr *f = &a->fattr;
	const uint32_t *w = in->mask;
	uint32_t type = 0, mode = 0, x, y;
	const uint8_t *s;
	int id;

	if (in->fhlen) {
		nfs_copy_fhi(&a->fh, in->fhlen, (const char *)in->fh);
		a->have_fh = 1;
	}

	for (id = 0; id < 64; id++) {
		if (!(w[id / 32] & (1U << (id % 32))))
			continue;
		switch (id) {
		case 1:
			type = rd32(&r);
			f->valid |= NFS_ATTR_FATTR_TYPE;
			break;
		case 3:
			f->change_attr = rd64(&r);
			f->valid |= NFS_ATTR_FATTR_CHANGE;
			break;
		case 4:
			f->size = rd64(&r);
			f->valid |= NFS_ATTR_FATTR_SIZE;
			break;
		case 8:
			f->fsid.major = rd64(&r);
			f->fsid.minor = rd64(&r);
			f->valid |= NFS_ATTR_FATTR_FSID;
			break;
		case 19:
			s = rdopaque(&r, &x);
			if (s && x <= NFS_MAXFHSIZE) {
				nfs_copy_fhi(&a->fh, x, (const char *)s);
				a->have_fh = 1;
			} else {
				return EIO;
			}
			break;
		case 20:
			f->fileid = rd64(&r);
			f->valid |= NFS_ATTR_FATTR_FILEID;
			break;
		case 21: a->files_avail = rd64(&r); break;
		case 22: a->files_free = rd64(&r); break;
		case 23: a->files_total = rd64(&r); break;
		case 29: a->maxname = rd32(&r); break;
		case 33:
			mode = rd32(&r);
			f->valid |= NFS_ATTR_FATTR_MODE;
			break;
		case 35:
			f->nlink = rd32(&r);
			f->valid |= NFS_ATTR_FATTR_NLINK;
			break;
		case 36:
			s = rdopaque(&r, &x);
			if (s)
				f->uid = name2id(s, x, 0);
			f->valid |= NFS_ATTR_FATTR_OWNER;
			break;
		case 37:
			s = rdopaque(&r, &x);
			if (s)
				f->gid = name2id(s, x, 1);
			f->valid |= NFS_ATTR_FATTR_GROUP;
			break;
		case 41:
			x = rd32(&r);
			y = rd32(&r);
			f->rdev = makedev(x, y);
			f->valid |= NFS_ATTR_FATTR_RDEV;
			break;
		case 42: a->space_avail = rd64(&r); break;
		case 43: a->space_free = rd64(&r); break;
		case 44: a->space_total = rd64(&r); break;
		case 45:
			f->du.nfs3.used = rd64(&r);
			f->valid |= NFS_ATTR_FATTR_SPACE_USED;
			break;
		case 47:
			rd_time(&r, &f->atime);
			f->valid |= NFS_ATTR_FATTR_ATIME;
			break;
		case 52:
			rd_time(&r, &f->ctime);
			f->valid |= NFS_ATTR_FATTR_CTIME;
			break;
		case 53:
			rd_time(&r, &f->mtime);
			f->valid |= NFS_ATTR_FATTR_MTIME;
			break;
		default:
			/* Never requested, so never expected. */
			return EIO;
		}
		if (r.err)
			return EIO;
	}

	f->mode = (mode & 07777) | nf4_to_fmt(type);
	return 0;
}

/* ---- operations --------------------------------------------------------- */

#define FHARGS(inode)	NFS_FH(inode)->data, NFS_FH(inode)->size

static int nfs4_refresh(struct hsfs_inode *inode, struct nfs_fattr *fattr)
{
	int err = nfs_refresh_inode(inode, fattr);

	return err < 0 ? -err : err;
}

/* Fetch and decode attributes of @inode into @a. */
static int get_attrs(struct hsfs_inode *inode, const uint32_t bm[2],
		     struct nfs4_attrs *a)
{
	struct h4_attr raw;
	int err;

	memset(a, 0, sizeof(*a));
	err = h4_getattr(NFS4_NFS(inode->sb), FHARGS(inode), bm, &raw);
	if (err)
		return err;
	err = decode_attrs(&raw, a);
	h4_attr_free(&raw);
	return err;
}

int hsi_nfs4_mount(struct nfs_context *nfs, const char *host,
		   const char *export, struct nfs_fh *root,
		   struct nfs_fattr *fattr)
{
	struct h4_attr raw;
	struct nfs4_attrs a;
	int err;

	h4_set_server(host);
	err = h4_mount(nfs, host, export, bm_attr, &raw);
	if (err)
		return err;
	memset(&a, 0, sizeof(a));
	err = decode_attrs(&raw, &a);
	if (!err && !a.have_fh)
		err = EIO;
	if (!err) {
		*root = a.fh;
		*fattr = a.fattr;
	}
	h4_attr_free(&raw);
	return err;
}

static int hsi_nfs4_getattr(struct hsfs_inode *inode, struct stat *st)
{
	struct nfs4_attrs a;
	int err;

	err = get_attrs(inode, bm_attr, &a);
	if (err)
		return err;
	err = nfs4_refresh(inode, &a.fattr);
	if (err)
		return err;
	hsfs_generic_fillattr(inode, st);
	return 0;
}

static int hsi_nfs4_lookup(struct hsfs_inode *parent, struct hsfs_inode **new,
			   const char *name)
{
	struct hsfs_super *sb = parent->sb;
	enum h4_lookup_kind kind = H4_LOOKUP_NAME;
	struct h4_attr raw;
	struct nfs4_attrs a;
	struct hsfs_inode *child;
	int err;

	if (!strcmp(name, "."))
		kind = H4_LOOKUP_SELF;
	else if (!strcmp(name, ".."))
		kind = H4_LOOKUP_PARENT;

	err = h4_lookup(NFS4_NFS(sb), FHARGS(parent), kind, name, bm_attr, &raw);
	if (err)
		return err;
	memset(&a, 0, sizeof(a));
	err = decode_attrs(&raw, &a);
	h4_attr_free(&raw);
	if (err)
		return err;
	if (!a.have_fh)
		return EIO;

	child = hsi_nfs_fhget(sb, &a.fh, &a.fattr);
	if (IS_ERR(child))
		return PTR_ERR(child);
	note_name(child, parent, name);
	*new = child;
	return 0;
}

static int hsi_nfs4_statfs(struct hsfs_inode *inode)
{
	struct hsfs_super *sb = inode->sb;
	struct nfs4_attrs a;
	int err;

	err = get_attrs(inode, bm_fsstat, &a);
	if (err)
		return err;
	sb->tbytes = a.space_total;
	sb->fbytes = a.space_free;
	sb->abytes = a.space_avail;
	sb->tfiles = a.files_total;
	sb->ffiles = a.files_free;
	sb->afiles = a.files_avail;
	if (a.maxname)
		sb->namlen = a.maxname;
	return 0;
}

static int hsi_nfs4_readlink(struct hsfs_inode *inode, char **link)
{
	return h4_readlink(NFS4_NFS(inode->sb), FHARGS(inode), link);
}

/* The ACCESS4_* bits have the same values as ACCESS3_*. */
static int hsi_nfs4_access(struct hsfs_inode *inode, int mask)
{
	uint32_t supported, granted, want = mask & 0x3f;
	int err;

	err = h4_access(NFS4_NFS(inode->sb), FHARGS(inode), want, &supported,
			&granted);
	if (err)
		return err;
	return ((want & supported) & ~granted) ? EACCES : 0;
}

/* ---- open state ------------------------------------------------------------- */

/*
 * The open state of one file.  All opens of a file by our single open-owner
 * share one stateid whose seqid grows with every OPEN, and a server answers
 * OLD_STATEID to an older seqid, so the opens of a file share one record that
 * always holds the newest stateid.  The file is CLOSEd with the last release.
 */
struct h4_wext {
	struct h4_wext *next;
	uint64_t off;
	uint32_t len;
	char data[];
};

struct h4_ostate {
	struct h4_ostate *next;
	uint8_t fh[128];
	uint32_t fhlen;
	struct h4_stateid sid;
	uint32_t gen;		/* client generation the stateid belongs to */
	int refs;

	/*
	 * Recovery (W4): when the server forgets our state the file is opened
	 * again with the same access modes.  rlock serializes that; anon: the
	 * file could not be opened again (renamed or removed), I/O goes on with
	 * the anonymous stateid.
	 */
	pthread_mutex_t rlock;
	uint32_t access;	/* union of the H4_ACCESS_* of all opens */
	int anon;

	/*
	 * UNSTABLE writes the server has not committed yet (milestone W3).
	 * They are kept until a COMMIT returns the verifier that the WRITEs
	 * returned; if it differs the server restarted and may have lost them,
	 * and they are sent again.  All of it is under wlock.
	 */
	pthread_mutex_t wlock;
	struct h4_wext *wext, **wtail;
	size_t wbytes;
	uint8_t wverf[H4_VERF_SIZE];	/* valid while wext != NULL */
};

/* What fi->fh points to for a file opened through hsi_nfs4_open() / create. */
struct h4_file {
	struct h4_ostate *os;	/* NULL: no OPEN state, anonymous stateid */
	uint32_t access;	/* H4_ACCESS_* this open asked for */
};

static struct h4_ostate *ostates;
static pthread_mutex_t ostate_lock = PTHREAD_MUTEX_INITIALIZER;

/*
 * All opens of a file share one stateid on the server, and the last CLOSE
 * ends it.  An OPEN that the server executes between our decision to close
 * and the CLOSE itself would get its stateid killed (BAD_STATEID on every
 * later read and write).  So an OPEN (up to the record of its result) and a
 * CLOSE (from the last reference to the reply) exclude each other.
 */
static pthread_mutex_t open_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;

/* Attach a new open of the file @fh/@fhlen, whose OPEN returned @res. */
static struct h4_file *file_new(const struct nfs_fh *fh,
				const struct h4_open_res *r, uint32_t access)
{
	struct h4_file *f = calloc(1, sizeof(*f));
	struct h4_ostate *os;

	if (!f || fh->size > sizeof(os->fh)) {
		free(f);
		return NULL;
	}
	f->access = access;
	pthread_mutex_lock(&ostate_lock);
	for (os = ostates; os; os = os->next)
		if (os->gen == r->gen && os->fhlen == fh->size &&
		    !memcmp(os->fh, fh->data, fh->size))
			break;
	if (!os) {
		os = calloc(1, sizeof(*os));
		if (!os) {
			pthread_mutex_unlock(&ostate_lock);
			free(f);
			return NULL;
		}
		pthread_mutex_init(&os->wlock, NULL);
		pthread_mutex_init(&os->rlock, NULL);
		os->wtail = &os->wext;
		memcpy(os->fh, fh->data, fh->size);
		os->fhlen = fh->size;
		os->gen = r->gen;
		os->sid = r->sid;
		os->next = ostates;
		ostates = os;
	} else if (r->sid.seqid > os->sid.seqid) {
		os->sid = r->sid;
	}
	os->refs++;
	os->access |= access;
	f->os = os;
	pthread_mutex_unlock(&ostate_lock);
	return f;
}

/* Where each inode was last seen, so that OPEN can use (parent, name). */
static pthread_mutex_t name_lock = PTHREAD_MUTEX_INITIALIZER;

static void note_name(struct hsfs_inode *child, struct hsfs_inode *parent,
		      const char *name)
{
	struct nfs_inode *ni = NFS_I(child);
	struct nfs_fh *pfh = NFS_FH(parent);

	if (!strcmp(name, ".") || !strcmp(name, "..") || S_ISDIR(child->i_mode))
		return;
	pthread_mutex_lock(&name_lock);
	if (!ni->pname || strcmp(ni->pname, name) ||
	    ni->pfhlen != pfh->size || memcmp(ni->pfh, pfh->data, pfh->size)) {
		char *copy = strdup(name);

		if (copy && pfh->size <= sizeof(ni->pfh)) {
			free(ni->pname);
			ni->pname = copy;
			memcpy(ni->pfh, pfh->data, pfh->size);
			ni->pfhlen = pfh->size;
		} else {
			free(copy);
		}
	}
	pthread_mutex_unlock(&name_lock);
}

/* A copy of the remembered parent handle and name; 0 if there is none. */
static int get_name(struct hsfs_inode *inode, uint8_t *pfh, uint32_t *pfhlen,
		    char **name)
{
	struct nfs_inode *ni = NFS_I(inode);
	int ok = 0;

	pthread_mutex_lock(&name_lock);
	if (ni->pname && ni->pfhlen) {
		*name = strdup(ni->pname);
		memcpy(pfh, ni->pfh, ni->pfhlen);
		*pfhlen = ni->pfhlen;
		ok = *name != NULL;
	}
	pthread_mutex_unlock(&name_lock);
	return ok;
}

static uint32_t access_of(int flags)
{
	switch (flags & O_ACCMODE) {
	case O_WRONLY:	return H4_ACCESS_WRITE;
	case O_RDWR:	return H4_ACCESS_READ | H4_ACCESS_WRITE;
	default:	return H4_ACCESS_READ;
	}
}

static struct h4_file *file_of(uint64_t fh)
{
	return (struct h4_file *)(uintptr_t)fh;
}

static int reopen_by_name(struct hsfs_inode *inode, uint32_t access,
			  struct h4_open_res *res);

/*
 * The server forgot our open state (it restarted, or the lease ran out): open
 * the file again, by reclaim if the server allows it, else by name.  Only one
 * thread does it; the others find the new stateid in place.
 */
static int os_recover(struct hsfs_inode *inode, struct h4_ostate *os)
{
	struct h4_open_res res;
	int err;

	pthread_mutex_lock(&os->rlock);
	if (os->gen == h4_client_gen()) {
		pthread_mutex_unlock(&os->rlock);
		return 0;
	}
	err = h4_reclaim(NFS4_NFS(inode->sb), os->fh, os->fhlen, os->access,
			 &res);
	if (err == ENOTRECOVERABLE)
		err = reopen_by_name(inode, os->access, &res);
	pthread_mutex_lock(&ostate_lock);
	if (!err) {
		os->sid = res.sid;
		os->gen = res.gen;
		os->anon = 0;
	} else if (err == ENOENT || err == ESTALE) {
		/* nothing to open: carry on without open state */
		os->gen = h4_client_gen();
		os->anon = 1;
		err = 0;
	}
	pthread_mutex_unlock(&ostate_lock);
	pthread_mutex_unlock(&os->rlock);
	return err;
}

/*
 * The stateid to use for I/O needing @need: *@sid is filled in and the result
 * is @sid, or NULL for the anonymous stateid.  *@err is set when the state
 * could not be recovered.
 */
static const struct h4_stateid *file_sid(struct hsfs_inode *inode,
					 struct h4_file *f, uint32_t need,
					 struct h4_stateid *sid, int *err)
{
	*err = 0;
	if (!f || !f->os)
		return NULL;
	if (f->os->gen != h4_client_gen()) {
		*err = os_recover(inode, f->os);
		if (*err)
			return NULL;
	}
	if (!(f->access & need) || f->os->anon)
		return NULL;
	pthread_mutex_lock(&ostate_lock);
	*sid = f->os->sid;
	pthread_mutex_unlock(&ostate_lock);
	return sid;
}

/*
 * An I/O request failed.  If it was because the server lost our state, mark
 * the file's state stale (unless another thread has recovered it already) and
 * say so: the caller asks file_sid() again and repeats the request.
 */
static int state_lost_retry(struct h4_file *f, const struct h4_stateid *used)
{
	struct h4_ostate *os = f ? f->os : NULL;

	if (!os || !used || !h4_state_lost())
		return 0;
	pthread_mutex_lock(&ostate_lock);
	if (h4_state_old() &&
	    memcmp(&os->sid, used, sizeof(*used))) {
		/* An OPEN of the same file (by another process) made the
		 * stateid newer since we copied it: nothing is lost, use the
		 * new one. */
		pthread_mutex_unlock(&ostate_lock);
		return 1;
	}
	if (!memcmp(os->sid.other, used->other, sizeof(used->other)))
		os->gen = h4_client_gen() - 1;
	pthread_mutex_unlock(&ostate_lock);
	return 1;
}

static struct h4_file *file_anon(uint32_t access)
{
	struct h4_file *f = calloc(1, sizeof(*f));

	if (f)
		f->access = access;
	return f;
}

/* ---- unstable writes -------------------------------------------------------- */

/* Commit when this much is waiting for a COMMIT: bounds the memory held. */
#define H4_WLOG_MAX (4u << 20)

static void wlog_clear(struct h4_ostate *os)
{
	while (os->wext) {
		struct h4_wext *e = os->wext;

		os->wext = e->next;
		free(e);
	}
	os->wtail = &os->wext;
	os->wbytes = 0;
}

/* Send everything in the log again, stable.  The stateid of the open may be
 * gone if the server restarted, so the anonymous stateid is used.  wlock is
 * held. */
static int wlog_resend(struct hsfs_super *sb, struct h4_ostate *os)
{
	struct h4_wext *e;

	for (e = os->wext; e; e = e->next) {
		uint64_t off = e->off;
		const char *p = e->data;
		uint32_t left = e->len;

		while (left) {
			struct h4_attr post;
			uint32_t n = 0, len = left < sb->wsize ? left :
					      (uint32_t)sb->wsize;
			int committed, err;

			err = h4_write(NFS4_NFS(sb), os->fh, os->fhlen, NULL, off,
				       p, len, H4_FILE_SYNC, bm_attr, &n,
				       &committed, NULL, &post);
			if (err)
				return err;
			h4_attr_free(&post);
			if (n == 0)
				return EIO;
			off += n;
			p += n;
			left -= n;
		}
	}
	wlog_clear(os);
	return 0;
}

/*
 * Test hook: NFS_FUSE_TEST_FLIP_VERIFIER=n makes the first n COMMITs look as
 * if the server had restarted, to exercise the resend (see t0020).
 */
static int flip_verifier(uint8_t *verf)
{
	static int left = -1;

	if (left < 0) {
		const char *e = getenv("NFS_FUSE_TEST_FLIP_VERIFIER");

		left = e ? atoi(e) : 0;
	}
	if (left > 0) {
		left--;
		verf[0] ^= 0xff;
		return 1;
	}
	return 0;
}

/* COMMIT what is in the log; if the server's verifier changed, resend it.
 * wlock is held. */
static int wlog_commit(struct hsfs_super *sb, struct h4_ostate *os)
{
	uint8_t verf[H4_VERF_SIZE];
	int err;

	if (!os->wext)
		return 0;
	err = h4_commit(NFS4_NFS(sb), os->fh, os->fhlen, verf);
	if (err)
		return err;
	flip_verifier(verf);
	if (!memcmp(verf, os->wverf, sizeof(verf))) {
		wlog_clear(os);
		return 0;
	}
	return wlog_resend(sb, os);
}

static int os_commit(struct hsfs_super *sb, struct h4_ostate *os)
{
	int err;

	if (!os)
		return 0;
	pthread_mutex_lock(&os->wlock);
	err = wlog_commit(sb, os);
	pthread_mutex_unlock(&os->wlock);
	return err;
}

static void hsi_nfs4_release(struct hsfs_inode *inode, uint64_t fh);

/* Drop one reference to @os; the last one closes the file on the server. */
static void ostate_put(struct nfs_context *nfs, struct h4_ostate *os)
{
	struct h4_ostate **pp;
	struct h4_stateid sid;
	uint8_t fh[128];
	uint32_t fhlen, gen;

	pthread_mutex_lock(&open_lock);
	pthread_mutex_lock(&ostate_lock);
	if (--os->refs > 0) {
		pthread_mutex_unlock(&ostate_lock);
		pthread_mutex_unlock(&open_lock);
		return;
	}
	for (pp = &ostates; *pp != os; pp = &(*pp)->next)
		;
	*pp = os->next;
	sid = os->sid;
	gen = os->gen;
	fhlen = os->fhlen;
	memcpy(fh, os->fh, fhlen);
	pthread_mutex_unlock(&ostate_lock);
	wlog_clear(os);
	pthread_mutex_destroy(&os->wlock);
	pthread_mutex_destroy(&os->rlock);
	free(os);
	h4_close(nfs, fh, fhlen, &sid, gen);
	pthread_mutex_unlock(&open_lock);
}

/* The open-state record of the file @inode, with a reference, or NULL when
 * the file is not open. */
static struct h4_ostate *ostate_of_inode(struct hsfs_inode *inode)
{
	const struct nfs_fh *fh = NFS_FH(inode);
	struct h4_ostate *os;

	pthread_mutex_lock(&ostate_lock);
	for (os = ostates; os; os = os->next)
		if (os->fhlen == fh->size && !memcmp(os->fh, fh->data, fh->size)) {
			os->refs++;
			break;
		}
	pthread_mutex_unlock(&ostate_lock);
	return os;
}

/* Make the unstable writes of @inode stable (before its size changes, so that
 * a resend cannot bring back data that was cut off). */
static int inode_commit(struct hsfs_inode *inode)
{
	struct h4_ostate *os = ostate_of_inode(inode);
	int err;

	if (!os)
		return 0;
	err = os_commit(inode->sb, os);
	ostate_put(NFS4_NFS(inode->sb), os);
	return err;
}

/* An OPEN we do not want to keep (it opened some other file than expected). */
static void drop_open(struct hsfs_super *sb, const struct h4_open_res *res,
		      const struct nfs_fh *fh)
{
	struct h4_file *f;

	if (!fh) {
		h4_close(NFS4_NFS(sb), res->obj.fh, res->obj.fhlen, &res->sid,
			 res->gen);
		return;
	}
	/* go through the shared record: that file may be open already */
	f = file_new(fh, res, 0);
	if (f) {
		ostate_put(NFS4_NFS(sb), f->os);
		free(f);
	}
}

/* Open the file of @inode again through the name it was last seen under.  The
 * name may belong to another file by now: that is ESTALE. */
static int reopen_by_name(struct hsfs_inode *inode, uint32_t access,
			  struct h4_open_res *res)
{
	struct hsfs_super *sb = inode->sb;
	uint8_t pfh[128];
	uint32_t pfhlen;
	char *name = NULL;
	struct nfs4_attrs a;
	int err;

	if (!get_name(inode, pfh, &pfhlen, &name))
		return ESTALE;
	err = h4_open(NFS4_NFS(sb), pfh, pfhlen, name, access, H4_NOCREATE,
		      NULL, bm_attr, res);
	free(name);
	if (err)
		return err;
	memset(&a, 0, sizeof(a));
	if (decode_attrs(&res->obj, &a) || !a.have_fh ||
	    a.fh.size != NFS_FH(inode)->size ||
	    memcmp(a.fh.data, NFS_FH(inode)->data, a.fh.size)) {
		/* another file: close that open, it is not ours */
		if (a.have_fh)
			h4_close(NFS4_NFS(sb), a.fh.data, a.fh.size, &res->sid,
				 res->gen);
		h4_attr_free(&res->obj);
		return ESTALE;
	}
	h4_attr_free(&res->obj);
	return 0;
}

/* The kernel passes O_TRUNC down to open (atomic_o_trunc): do the truncation
 * here, with the stateid just obtained. */
static int open_truncate(struct hsfs_inode *inode, struct h4_file *f, int flags)
{
	struct hsfs_iattr at;
	struct h4_sattr sa;
	struct h4_attr raw;
	struct h4_stateid tmp;
	const struct h4_stateid *sid;
	int err;

	if (!(flags & O_TRUNC))
		return 0;
	err = inode_commit(inode);	/* earlier writes must not come back */
	if (err)
		return err;
	memset(&at, 0, sizeof(at));
	at.valid = HSFS_ATTR_SIZE;
	at.size = 0;
	err = encode_sattr(&sa, &at);
	if (err)
		return err;
	for (int tries = 0; ; tries++) {
		sid = file_sid(inode, f, H4_ACCESS_WRITE, &tmp, &err);
		if (err)
			return err;
		err = h4_setattr_sid(NFS4_NFS(inode->sb), FHARGS(inode), sid,
				     &sa, bm_attr, &raw);
		if (err && tries < 3 && state_lost_retry(f, sid))
			continue;
		break;
	}
	if (err)
		return err;
	refresh_from(inode, &raw);
	return 0;
}

static int do_open(struct hsfs_inode *inode, int flags, uint64_t *fhp)
{
	struct hsfs_super *sb = inode->sb;
	uint32_t access = access_of(flags);
	uint8_t pfh[128];
	uint32_t pfhlen;
	char *name = NULL;
	struct h4_open_res res;
	struct nfs4_attrs a;
	struct h4_file *f = NULL;
	int err;

	if (!get_name(inode, pfh, &pfhlen, &name))
		goto anonymous;		/* never seen under a name */

	err = h4_open(NFS4_NFS(sb), pfh, pfhlen, name, access, H4_NOCREATE,
		      NULL, bm_attr, &res);
	free(name);
	if (err == ENOENT || err == ESTALE)
		goto anonymous;		/* the name is stale (renamed, removed) */
	if (err)
		return err;

	/* The name may now belong to another file: check it is ours. */
	memset(&a, 0, sizeof(a));
	if (decode_attrs(&res.obj, &a) || !a.have_fh ||
	    a.fh.size != NFS_FH(inode)->size ||
	    memcmp(a.fh.data, NFS_FH(inode)->data, a.fh.size)) {
		/* drop the open we just made of the other file */
		drop_open(sb, &res, a.have_fh ? &a.fh : NULL);
		h4_attr_free(&res.obj);
		goto anonymous;
	}
	nfs4_refresh(inode, &a.fattr);
	h4_attr_free(&res.obj);
	f = file_new(NFS_FH(inode), &res, access);
	if (!f) {
		h4_close(NFS4_NFS(sb), FHARGS(inode), &res.sid, res.gen);
		return ENOMEM;
	}
	err = open_truncate(inode, f, flags);
	if (err) {
		hsi_nfs4_release(inode, (uint64_t)(uintptr_t)f);
		return err;
	}
	*fhp = (uint64_t)(uintptr_t)f;
	return 0;

anonymous:
	f = file_anon(access);
	if (!f)
		return ENOMEM;
	err = open_truncate(inode, f, flags);
	if (err) {
		free(f);
		return err;
	}
	*fhp = (uint64_t)(uintptr_t)f;
	return 0;
}

static int hsi_nfs4_open(struct hsfs_inode *inode, int flags, uint64_t *fhp)
{
	int err;

	pthread_mutex_lock(&open_lock);
	err = do_open(inode, flags, fhp);
	pthread_mutex_unlock(&open_lock);
	return err;
}

static void hsi_nfs4_release(struct hsfs_inode *inode, uint64_t fh)
{
	struct h4_file *f = file_of(fh);

	if (!f)
		return;
	if (f->os) {
		/* flush() has reported errors already; this is the last chance
		 * to get the data out before the file is closed. */
		os_commit(inode->sb, f->os);
		ostate_put(NFS4_NFS(inode->sb), f->os);
	}
	free(f);
}

static int hsi_nfs4_read(struct hsfs_rw_info *rw)
{
	struct h4_stateid tmp;
	const struct h4_stateid *sid;
	uint32_t n = 0;
	int err, eof = 0;

	rw->ret_count = 0;
	rw->eof = 0;
	for (int tries = 0; ; tries++) {
		struct h4_file *f = file_of(rw->fh);

		sid = file_sid(rw->inode, f, H4_ACCESS_READ, &tmp, &err);
		if (err)
			return err;
		err = h4_read(NFS4_NFS(rw->inode->sb), FHARGS(rw->inode), sid,
			      rw->rw_off, rw->rw_size, rw->data.data_val, &n,
			      &eof);
		if (err && tries < 3 && state_lost_retry(f, sid))
			continue;
		break;
	}
	if (err)
		return err;
	rw->ret_count = n;
	rw->eof = eof;
	return 0;
}

/*
 * Writes go out UNSTABLE: the server may keep them in memory.  Each is kept
 * (see wlog_*) until fsync, flush (close), a size change or the last release
 * COMMITs it.  A write on a file without open state, or one that must be
 * synchronous (direct I/O), goes out FILE_SYNC.
 */
static int hsi_nfs4_write(struct hsfs_rw_info *rw)
{
	struct h4_file *f = file_of(rw->fh);
	struct h4_ostate *os = f ? f->os : NULL;
	struct h4_stateid tmp;
	const struct h4_stateid *sid;
	struct h4_attr post;
	uint8_t verf[H4_VERF_SIZE];
	uint32_t n = 0, len;
	int err, committed, stable;

	rw->ret_count = 0;
	if (f && !(f->access & H4_ACCESS_WRITE))
		return EBADF;
	len = rw->rw_size < rw->inode->sb->wsize ? rw->rw_size :
	      (uint32_t)rw->inode->sb->wsize;
	stable = (os && rw->stable != HSFS_FILE_SYNC) ? H4_UNSTABLE : H4_FILE_SYNC;

	if (os)
		pthread_mutex_lock(&os->wlock);
	for (int tries = 0; ; tries++) {
		sid = file_sid(rw->inode, f, H4_ACCESS_WRITE, &tmp, &err);
		if (err)
			goto out;
		err = h4_write(NFS4_NFS(rw->inode->sb), FHARGS(rw->inode), sid,
			       rw->rw_off, rw->data.data_val, len, stable,
			       bm_attr, &n, &committed, verf, &post);
		if (err && tries < 3 && state_lost_retry(f, sid))
			continue;
		break;
	}
	if (err)
		goto out;
	refresh_from(rw->inode, &post);
	if (n == 0) {
		err = EIO;	/* never loop on a server that takes nothing */
		goto out;
	}

	if (committed == H4_UNSTABLE && os) {
		struct h4_wext *e;

		/* An earlier unstable write was made under another verifier:
		 * the server restarted since, send those again. */
		if (os->wext && memcmp(os->wverf, verf, sizeof(verf))) {
			err = wlog_resend(rw->inode->sb, os);
			if (err)
				goto out;
		}
		e = malloc(sizeof(*e) + n);
		if (!e) {
			err = ENOMEM;
			goto out;
		}
		e->next = NULL;
		e->off = rw->rw_off;
		e->len = n;
		memcpy(e->data, rw->data.data_val, n);
		*os->wtail = e;
		os->wtail = &e->next;
		os->wbytes += n;
		memcpy(os->wverf, verf, sizeof(verf));
		if (os->wbytes >= H4_WLOG_MAX) {
			err = wlog_commit(rw->inode->sb, os);
			if (err)
				goto out;
		}
	}
	rw->ret_count = n;
out:
	if (os)
		pthread_mutex_unlock(&os->wlock);
	return err;
}

/* fsync(2) and close(2): the data must be stable on the server. */
static int hsi_nfs4_fsync(struct hsfs_inode *inode, uint64_t fh,
			  int datasync _U_)
{
	struct h4_file *f = file_of(fh);

	if (f && f->os)
		return os_commit(inode->sb, f->os);
	return inode_commit(inode);
}

static int hsi_nfs4_flush(struct hsfs_inode *inode, uint64_t fh)
{
	return hsi_nfs4_fsync(inode, fh, 0);
}

/* ---- namespace changes and setattr ----------------------------------------- */

/* Decode @raw and bring @dir up to date from it.  A failure only costs a
 * cache refresh, so it is not reported. */
static void refresh_from(struct hsfs_inode *inode, struct h4_attr *raw)
{
	struct nfs4_attrs a;

	memset(&a, 0, sizeof(a));
	if (!decode_attrs(raw, &a)) {
		/* The reply to a change of our own: nothing to compare with. */
		a.fattr.valid |= NFS_ATTR_FATTR_OWNOP;
		nfs4_refresh(inode, &a.fattr);
	}
	h4_attr_free(raw);
}

/* Turn the object attributes of a CREATE into an inode. */
static int inode_from(struct hsfs_super *sb, struct h4_attr *raw,
		      struct hsfs_inode **new)
{
	struct nfs4_attrs a;
	struct hsfs_inode *child;
	int err;

	memset(&a, 0, sizeof(a));
	err = decode_attrs(raw, &a);
	h4_attr_free(raw);
	if (err)
		return err;
	if (!a.have_fh)
		return EIO;
	child = hsi_nfs_fhget(sb, &a.fh, &a.fattr);
	if (IS_ERR(child))
		return PTR_ERR(child);
	*new = child;
	return 0;
}

static int do_create(struct hsfs_inode *parent, struct hsfs_inode **new,
		     uint32_t type, const char *name, const char *linktext,
		     mode_t mode, dev_t rdev)
{
	struct h4_sattr sa;
	struct h4_attr obj, dir;
	int err;

	*new = NULL;
	err = encode_mode(&sa, mode, parent);
	if (err)
		return err;
	err = h4_create(NFS4_NFS(parent->sb), FHARGS(parent), type, name,
			linktext, major(rdev), minor(rdev), &sa, bm_attr, &obj,
			&dir);
	if (err)
		return err;
	refresh_from(parent, &dir);
	return inode_from(parent->sb, &obj, new);
}

static int hsi_nfs4_mkdir(struct hsfs_inode *parent, struct hsfs_inode **new,
			  const char *name, mode_t mode)
{
	return do_create(parent, new, NF4DIR, name, NULL, mode, 0);
}

static int hsi_nfs4_symlink(struct hsfs_inode *parent, struct hsfs_inode **new,
			    const char *link, const char *name)
{
	struct h4_sattr sa;
	struct h4_attr obj, dir;
	int err;

	*new = NULL;
	err = encode_mode(&sa, 0777, parent);	/* the mode of a symlink is not used */
	if (err)
		return err;
	err = h4_create(NFS4_NFS(parent->sb), FHARGS(parent), NF4LNK, name,
			link, 0, 0, &sa, bm_attr, &obj, &dir);
	if (err)
		return err;
	refresh_from(parent, &dir);
	return inode_from(parent->sb, &obj, new);
}

static int hsi_nfs4_create_open(struct hsfs_inode *parent,
				struct hsfs_inode **new, const char *name,
				mode_t mode, int flags, uint64_t *fhp);

static int hsi_nfs4_mknod(struct hsfs_inode *parent, struct hsfs_inode **new,
			  const char *name, mode_t mode, dev_t rdev)
{
	uint32_t type;

	*new = NULL;
	switch (mode & S_IFMT) {
	case S_IFIFO:	type = NF4FIFO; break;
	case S_IFSOCK:	type = NF4SOCK; break;
	case S_IFCHR:	type = NF4CHR; break;
	case S_IFBLK:	type = NF4BLK; break;
	case S_IFREG:
	case 0: {
		/* a regular file is OPEN(CREATE), then closed again */
		uint64_t fh;
		int err = hsi_nfs4_create_open(parent, new, name, mode,
					       O_WRONLY | O_EXCL, &fh);

		if (!err)
			hsi_nfs4_release(*new, fh);
		return err;
	}
	default:
		return EINVAL;
	}
	return do_create(parent, new, type, name, NULL, mode, rdev);
}

/* REMOVE removes anything, so check the type first to give the errors POSIX
 * wants: unlink of a directory is EISDIR, rmdir of a file is ENOTDIR. */
static int do_remove(struct hsfs_inode *parent, const char *name, int want_dir)
{
	struct h4_attr raw, dir;
	struct nfs4_attrs a;
	int err;

	err = h4_lookup(NFS4_NFS(parent->sb), FHARGS(parent), H4_LOOKUP_NAME,
			name, bm_attr, &raw);
	if (err)
		return err;
	memset(&a, 0, sizeof(a));
	err = decode_attrs(&raw, &a);
	h4_attr_free(&raw);
	if (err)
		return err;
	if (want_dir && !S_ISDIR(a.fattr.mode))
		return ENOTDIR;
	if (!want_dir && S_ISDIR(a.fattr.mode))
		return EISDIR;

	err = h4_remove(NFS4_NFS(parent->sb), FHARGS(parent), name, bm_attr,
			&dir);
	if (err)
		return err;
	refresh_from(parent, &dir);
	return 0;
}

static int hsi_nfs4_unlink(struct hsfs_inode *parent, const char *name)
{
	return do_remove(parent, name, 0);
}

static int hsi_nfs4_rmdir(struct hsfs_inode *parent, const char *name)
{
	return do_remove(parent, name, 1);
}

static int hsi_nfs4_rename(struct hsfs_inode *parent, const char *name,
			   struct hsfs_inode *newparent, const char *newname)
{
	struct h4_attr src, dst;
	int err;

	err = h4_rename(NFS4_NFS(parent->sb), FHARGS(parent), name,
			FHARGS(newparent), newname, bm_attr, &src, &dst);
	if (err)
		return err;
	refresh_from(parent, &src);
	if (newparent != parent)
		refresh_from(newparent, &dst);
	else
		h4_attr_free(&dst);
	return 0;
}

static int hsi_nfs4_link(struct hsfs_inode *inode, struct hsfs_inode *newparent,
			 const char *name)
{
	struct h4_attr file, dir;
	int err;

	err = h4_link(NFS4_NFS(inode->sb), FHARGS(inode), FHARGS(newparent),
		      name, bm_attr, &file, &dir);
	if (err)
		return err;
	refresh_from(newparent, &dir);
	refresh_from(inode, &file);
	return 0;
}

static int hsi_nfs4_setattr(struct hsfs_inode *inode, struct nfs_fattr *fattr,
			    struct hsfs_iattr *attr)
{
	struct h4_sattr sa;
	struct h4_attr raw;
	struct nfs4_attrs a;
	int err;

	if (attr->valid & HSFS_ATTR_SIZE) {
		err = inode_commit(inode);	/* a resend must not undo it */
		if (err)
			return err;
	}
	err = encode_sattr(&sa, attr);
	if (err)
		return err;
	err = h4_setattr(NFS4_NFS(inode->sb), FHARGS(inode), &sa, bm_attr, &raw);
	if (err)
		return err;
	memset(&a, 0, sizeof(a));
	err = decode_attrs(&raw, &a);
	h4_attr_free(&raw);
	if (err)
		return err;
	*fattr = a.fattr;
	return 0;
}

/* Create (and open) a regular file with OPEN(CREATE). */
static int do_create_open(struct hsfs_inode *parent,
				struct hsfs_inode **new, const char *name,
				mode_t mode, int flags, uint64_t *fhp)
{
	uint32_t access = access_of(flags);
	struct hsfs_iattr at;
	struct h4_sattr sa;
	struct h4_open_res res;
	struct h4_file *f;
	int err;

	*new = NULL;
	memset(&at, 0, sizeof(at));
	at.valid = HSFS_ATTR_MODE;
	at.mode = mode & 07777;
	caller_owner(&at, parent);
	if ((flags & O_TRUNC) && !(flags & O_EXCL)) {
		at.valid |= HSFS_ATTR_SIZE;	/* UNCHECKED: truncate if it exists */
		at.size = 0;
	}
	err = encode_sattr(&sa, &at);
	if (err)
		return err;
	err = h4_open(NFS4_NFS(parent->sb), FHARGS(parent), name, access,
		      (flags & O_EXCL) ? H4_CREATE_GUARDED : H4_CREATE_UNCHECKED,
		      &sa, bm_attr, &res);
	if (err)
		return err;
	refresh_from(parent, &res.dir);
	err = inode_from(parent->sb, &res.obj, new);
	if (err) {
		/* no handle to track it by; the lease will expire it */
		return err;
	}
	f = file_new(NFS_FH(*new), &res, access);
	if (!f) {
		h4_close(NFS4_NFS(parent->sb), FHARGS(*new), &res.sid, res.gen);
		hsfs_iput(*new);
		*new = NULL;
		return ENOMEM;
	}
	note_name(*new, parent, name);
	*fhp = (uint64_t)(uintptr_t)f;
	return 0;
}

static int hsi_nfs4_create_open(struct hsfs_inode *parent,
				struct hsfs_inode **new, const char *name,
				mode_t mode, int flags, uint64_t *fhp)
{
	int err;

	pthread_mutex_lock(&open_lock);
	err = do_create_open(parent, new, name, mode, flags, fhp);
	pthread_mutex_unlock(&open_lock);
	return err;
}

/* ---- READDIR ----------------------------------------------------------- */

static void ctx_free(struct hsfs_readdir_ctx *ctx)
{
	while (ctx) {
		struct hsfs_readdir_ctx *next = ctx->next;

		free(ctx->name);
		if (ctx->inode)
			hsfs_iput(ctx->inode);
		free(ctx);
		ctx = next;
	}
}

static unsigned int clamp_u(unsigned int v, unsigned int lo, unsigned int hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

/*
 * An NFSv4 server never lists "." and "..", but POSIX readdir (and ls -a)
 * expects them, and the NFSv3 server provides them.  They are added at the
 * start of a listing, and every offset we give the kernel increases along the
 * listing (newer kernels do not like offsets that go backwards):
 *   "." is offset 1, ".." is offset 2, a server cookie c is offset c + 2.
 * A listing resumed at offset
 *   0   starts from the beginning: "." ".." then the server's entries
 *   1   continues with ".." then the server's entries
 *   2   continues with the server's entries from its cookie 0
 *   n>2 continues after the server's cookie n - 2
 * Both stand for the directory itself: the kernel ignores their attributes.
 */
#define COOKIE_DOT	1ULL
#define COOKIE_DOTDOT	2ULL
#define COOKIE_SHIFT	2ULL

static struct hsfs_readdir_ctx *dot_entry(struct hsfs_inode *dir,
					  const char *name, uint64_t cookie,
					  int plus)
{
	struct hsfs_readdir_ctx *c = calloc(1, sizeof(*c));

	if (!c)
		return NULL;
	c->name = strdup(name);
	if (!c->name) {
		free(c);
		return NULL;
	}
	c->off = cookie;
	c->stbuf.st_ino = dir->real_ino;
	c->stbuf.st_mode = S_IFDIR;
	if (plus)
		c->inode = hsfs_ilookup(dir->sb, dir->ino);	/* takes a reference */
	return c;
}

static int do_readdir(struct hsfs_inode *parent, unsigned int count,
		      uint64_t cookie, struct hsfs_readdir_ctx **hrc, int plus)
{
	struct hsfs_super *sb = parent->sb;
	struct nfs_inode *nfsi = NFS_I(parent);
	struct hsfs_readdir_ctx *head = NULL, *tail = NULL, *c;
	struct h4_dirent *list = NULL, *de;
	int err, eof;

	*hrc = NULL;

#define APPEND(entry) do {				\
		if (tail)				\
			tail->next = (entry);		\
		else					\
			head = (entry);			\
		tail = (entry);				\
	} while (0)

	if (cookie == 0 || cookie == COOKIE_DOT) {
		if (cookie == 0) {
			c = dot_entry(parent, ".", COOKIE_DOT, plus);
			if (!c) {
				err = ENOMEM;
				goto fail;
			}
			APPEND(c);
		}
		c = dot_entry(parent, "..", COOKIE_DOTDOT, plus);
		if (!c) {
			err = ENOMEM;
			goto fail;
		}
		APPEND(c);
	}
	if (cookie <= COOKIE_DOTDOT)
		cookie = 0;		/* the server's listing starts here */
	else
		cookie -= COOKIE_SHIFT;

	err = h4_readdir(NFS4_NFS(sb), FHARGS(parent), cookie,
			 (uint8_t *)&nfsi->cookieverf,
			 clamp_u(count, 1024, 1U << 20),
			 clamp_u(count * (plus ? 4 : 2), plus ? 32768 : 8192,
				 1U << 20),
			 plus ? bm_dirent_plus : bm_dirent, &list, &eof);
	if (err)
		goto fail;

	for (de = list; de; de = de->next) {
		struct nfs4_attrs a;

		if (!strcmp(de->name, ".") || !strcmp(de->name, ".."))
			continue;
		memset(&a, 0, sizeof(a));
		err = decode_attrs(&de->attr, &a);
		if (err)
			goto fail;

		c = calloc(1, sizeof(*c));
		if (!c) {
			err = ENOMEM;
			goto fail;
		}
		APPEND(c);

		c->name = de->name;
		de->name = NULL;	/* now owned by the context */
		c->off = de->cookie + COOKIE_SHIFT;
		c->stbuf.st_ino = a.fattr.fileid;
		c->stbuf.st_mode = a.fattr.mode & S_IFMT;

		if (plus) {
			struct hsfs_inode *child = NULL;

			if (a.have_fh) {
				child = hsi_nfs_fhget(sb, &a.fh, &a.fattr);
				if (IS_ERR(child)) {
					err = PTR_ERR(child);
					goto fail;
				}
				note_name(child, parent, c->name);
			} else {
				/* The server did not return a handle. */
				err = hsi_nfs4_lookup(parent, &child, c->name);
				if (err)
					goto fail;
			}
			c->inode = child;
		}
	}
#undef APPEND
	h4_dirlist_free(list);
	*hrc = head;
	return 0;
fail:
	ctx_free(head);
	h4_dirlist_free(list);
	return err;
}

static int hsi_nfs4_readdir(struct hsfs_inode *parent, unsigned int count,
			    uint64_t cookie, struct hsfs_readdir_ctx **hrc)
{
	return do_readdir(parent, count, cookie, hrc, 0);
}

static int hsi_nfs4_readdir_plus(struct hsfs_inode *parent, unsigned int count,
				 uint64_t cookie, struct hsfs_readdir_ctx **hrc,
				 unsigned int maxcount _U_)
{
	return do_readdir(parent, count, cookie, hrc, 1);
}

/* ---- Protocol tables --------------------------------------------------- */

const struct hsfs_nfs_ops hsi_nfs4_ops = {
	.name		= "nfs4",
	.getattr	= hsi_nfs4_getattr,
	.lookup		= hsi_nfs4_lookup,
	.readlink	= hsi_nfs4_readlink,
	.access		= hsi_nfs4_access,
	.statfs		= hsi_nfs4_statfs,
	.readdir	= hsi_nfs4_readdir,
	.readdir_plus	= hsi_nfs4_readdir_plus,
	.read		= hsi_nfs4_read,
	.write		= hsi_nfs4_write,
	.open		= hsi_nfs4_open,
	.release	= hsi_nfs4_release,
	.create_open	= hsi_nfs4_create_open,
	.fsync		= hsi_nfs4_fsync,
	.flush		= hsi_nfs4_flush,
	.mkdir		= hsi_nfs4_mkdir,
	.mknod		= hsi_nfs4_mknod,
	.symlink	= hsi_nfs4_symlink,
	.link		= hsi_nfs4_link,
	.unlink		= hsi_nfs4_unlink,
	.rmdir		= hsi_nfs4_rmdir,
	.rename		= hsi_nfs4_rename,
};

static struct hsfs_super_ops hsi_nfs4_sop = {
	.alloc_inode	= nfs_alloc_inode,
	.destroy_inode	= nfs_destroy_inode,
	.setattr	= hsi_nfs4_setattr,
};

void hsi_nfs4_shutdown(void)
{
	h4_state_shutdown();
}

int hsi_nfs4_fill_super(struct hsfs_super *sb, struct nfs_context *nfs,
			const struct nfs_fh *rootfh, uint64_t readmax,
			uint64_t writemax)
{
	struct nfs4_attrs a;
	struct h4_attr raw;
	struct nfs_fh fh;
	struct hsfs_inode *root;
	int err;

	sb->version = 4;
	sb->sop = &hsi_nfs4_sop;
	sb->nops = &hsi_nfs4_ops;
	sb->private = nfs;
	sb->curr_id = 0;

	/* Defaults the same as for NFSv3. */
	sb->acregmin = sb->acregmin ?: 3;
	sb->acregmax = sb->acregmax ?: 60;
	sb->acdirmin = sb->acdirmin ?: 30;
	sb->acdirmax = sb->acdirmax ?: 60;
	sb->bsize = hsfs_block_size(sb->bsize, &sb->bsize_bits);
	sb->namlen = 255;
	sb->rsize = clamp_u(readmax ? readmax : 65536, 4096, 128 * 1024);
	sb->wsize = clamp_u(writemax ? writemax : 65536, 4096, 128 * 1024);

	err = hsfs_init_icache(sb);
	if (err)
		return err;

	/* Get the root attributes ourselves instead of trusting libnfs' copy. */
	nfs_copy_fh(&fh, rootfh);
	memset(&a, 0, sizeof(a));
	err = h4_getattr(nfs, fh.data, fh.size, bm_attr, &raw);
	if (err)
		return err;
	err = decode_attrs(&raw, &a);
	h4_attr_free(&raw);
	if (err)
		return err;


	root = hsi_nfs_fhget(sb, &fh, &a.fattr);
	if (IS_ERR(root))
		return PTR_ERR(root);
	sb->root = root;
	return 0;
}
