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
#include <grp.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysmacros.h>

#include "hsfs.h"
#include "hsfs_nfs.h"
#include "hsfs_nfs_ops.h"
#include "hsi_nfs4.h"
#include "hsi_nfs4_rpc.h"
#include <hsfs/err.h>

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
		return -PTR_ERR(child);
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

static int hsi_nfs4_read(struct hsfs_rw_info *rw)
{
	uint32_t n = 0;
	int err, eof = 0;

	rw->ret_count = 0;
	rw->eof = 0;
	err = h4_read(NFS4_NFS(rw->inode->sb), FHARGS(rw->inode), rw->rw_off,
		      rw->rw_size, rw->data.data_val, &n, &eof);
	if (err)
		return err;
	rw->ret_count = n;
	rw->eof = eof;
	return 0;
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

static int do_readdir(struct hsfs_inode *parent, unsigned int count,
		      uint64_t cookie, struct hsfs_readdir_ctx **hrc, int plus)
{
	struct hsfs_super *sb = parent->sb;
	struct nfs_inode *nfsi = NFS_I(parent);
	struct hsfs_readdir_ctx *head = NULL, *tail = NULL;
	struct h4_dirent *list, *de;
	int err, eof;

	*hrc = NULL;
	err = h4_readdir(NFS4_NFS(sb), FHARGS(parent), cookie,
			 (uint8_t *)&nfsi->cookieverf,
			 clamp_u(count, 1024, 1U << 20),
			 clamp_u(count * (plus ? 4 : 2), plus ? 32768 : 8192,
				 1U << 20),
			 plus ? bm_dirent_plus : bm_dirent, &list, &eof);
	if (err)
		return err;

	for (de = list; de; de = de->next) {
		struct hsfs_readdir_ctx *c;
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
		if (tail)
			tail->next = c;
		else
			head = c;
		tail = c;

		c->name = de->name;
		de->name = NULL;	/* now owned by the context */
		c->off = de->cookie;
		c->stbuf.st_ino = a.fattr.fileid;
		c->stbuf.st_mode = a.fattr.mode & S_IFMT;

		if (plus) {
			struct hsfs_inode *child = NULL;

			if (a.have_fh) {
				child = hsi_nfs_fhget(sb, &a.fh, &a.fattr);
				if (IS_ERR(child)) {
					err = -PTR_ERR(child);
					goto fail;
				}
			} else {
				/* The server did not return a handle. */
				err = hsi_nfs4_lookup(parent, &child, c->name);
				if (err)
					goto fail;
			}
			c->inode = child;
		}
	}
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
	/* TODO: .open/.release with real OPEN state, then the write side */
};

static int hsi_nfs4_setattr(struct hsfs_inode *inode _U_,
			    struct nfs_fattr *fattr _U_,
			    struct hsfs_iattr *attr _U_)
{
	return ENOSYS;
}

static struct hsfs_super_ops hsi_nfs4_sop = {
	.alloc_inode	= nfs_alloc_inode,
	.destroy_inode	= nfs_destroy_inode,
	.setattr	= hsi_nfs4_setattr,
};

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
		return -PTR_ERR(root);
	sb->root = root;
	return 0;
}
