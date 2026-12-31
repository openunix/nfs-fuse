/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * This file is part of nfs-fuse, the FUSE implementation of NFS Client.
 *
 * Synchronous NFSv4.0 operations on top of libnfs' raw COMPOUND interface.
 *
 * The interface only uses plain C types.  libnfs' XDR header redefines types
 * (CLIENT, svc_req, ...) that libtirpc, used by the rest of nfs-fuse, also
 * declares, so the two can never be included in one translation unit: all
 * COMPOUND building and parsing lives in hsi_nfs4_rpc.c, and the callers
 * (hsi_nfs4.c) only see raw attribute bytes, file handles and strings.
 *
 * All functions return 0 or a positive errno.  Calls are serialized: there is
 * a single connection and libnfs' event loop is not thread safe.
 */
#ifndef _HSI_NFS4_RPC_H_
#define _HSI_NFS4_RPC_H_

#include <stddef.h>
#include <stdint.h>

struct nfs_context;

#define H4_FHSIZE	128

/* A fattr4 as received: the attribute bitmap, the raw XDR values, and the
 * file handle when one was returned (GETFH, or the filehandle attribute). */
struct h4_attr {
	uint32_t mask[2];
	uint8_t *vals;
	uint32_t vlen;
	uint8_t fh[H4_FHSIZE];
	uint32_t fhlen;			/* 0: none */
};

struct h4_dirent {
	char *name;
	uint64_t cookie;
	struct h4_attr attr;
	struct h4_dirent *next;
};

enum h4_lookup_kind {
	H4_LOOKUP_NAME,		/* a name in the directory */
	H4_LOOKUP_SELF,		/* "." */
	H4_LOOKUP_PARENT,	/* ".." */
};

/* An encoded attribute list for CREATE and SETATTR: the bitmap and the XDR
 * values, built by the caller (hsi_nfs4.c). */
#define H4_SATTR_MAX	2048
struct h4_sattr {
	uint32_t mask[2];
	uint32_t vlen;
	uint8_t vals[H4_SATTR_MAX];
};

void h4_attr_free(struct h4_attr *a);
void h4_dirlist_free(struct h4_dirent *list);

int h4_getattr(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	       const uint32_t bm[2], struct h4_attr *out);

/* PUTFH dir, LOOKUP/LOOKUPP, GETFH, GETATTR: @out carries the new handle. */
int h4_lookup(struct nfs_context *nfs, const uint8_t *dirfh, uint32_t dirfhlen,
	      enum h4_lookup_kind kind, const char *name,
	      const uint32_t bm[2], struct h4_attr *out);

int h4_readlink(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
		char **link);

int h4_access(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	      uint32_t mask, uint32_t *supported, uint32_t *granted);

/* An NFSv4 stateid (RFC 7530 section 3.3.12). */
struct h4_stateid {
	uint32_t seqid;
	uint8_t other[12];
};

/* Reads with @sid, or the anonymous stateid when @sid is NULL.  At most
 * @count bytes go into @buf. */
int h4_read(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	    const struct h4_stateid *sid, uint64_t offset, uint32_t count,
	    void *buf, uint32_t *nread, int *eof);

/* @verf is the cookie verifier from the previous call (ignored for cookie 0)
 * and receives the new one. */
int h4_readdir(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	       uint64_t cookie, uint8_t verf[8], uint32_t dircount,
	       uint32_t maxcount, const uint32_t bm[2],
	       struct h4_dirent **list, int *eof);

/*
 * Namespace changes.  Each also asks for the attributes of the directories it
 * changed (and of the new object), so the inode cache needs no extra call.
 * Output arguments are only valid when 0 is returned.  @type is an
 * nfs_ftype4 value (NF4DIR, NF4LNK, NF4BLK, NF4CHR, NF4SOCK, NF4FIFO).
 */

/* PUTFH dir, CREATE, GETFH, GETATTR(new), PUTFH dir, GETATTR(dir) */
int h4_create(struct nfs_context *nfs, const uint8_t *dirfh, uint32_t dirfhlen,
	      uint32_t type, const char *name, const char *linktext,
	      uint32_t dev1, uint32_t dev2, const struct h4_sattr *sa,
	      const uint32_t bm[2], struct h4_attr *obj, struct h4_attr *dir);

/* PUTFH dir, REMOVE, GETATTR(dir) */
int h4_remove(struct nfs_context *nfs, const uint8_t *dirfh, uint32_t dirfhlen,
	      const char *name, const uint32_t bm[2], struct h4_attr *dir);

/* PUTFH src, SAVEFH, PUTFH dst, RENAME, GETATTR(dst), RESTOREFH, GETATTR(src) */
int h4_rename(struct nfs_context *nfs, const uint8_t *srcfh, uint32_t srcfhlen,
	      const char *name, const uint8_t *dstfh, uint32_t dstfhlen,
	      const char *newname, const uint32_t bm[2],
	      struct h4_attr *srcdir, struct h4_attr *dstdir);

/* PUTFH file, SAVEFH, PUTFH dir, LINK, GETATTR(dir), PUTFH file, GETATTR(file) */
int h4_link(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	    const uint8_t *dirfh, uint32_t dirfhlen, const char *name,
	    const uint32_t bm[2], struct h4_attr *file, struct h4_attr *dir);

/* The same with an open stateid (NULL: anonymous), for a truncating open. */
int h4_setattr_sid(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
		   const struct h4_stateid *sid, const struct h4_sattr *sa,
		   const uint32_t bm[2], struct h4_attr *out);

/* PUTFH, SETATTR(anonymous stateid), GETATTR */
int h4_setattr(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	       const struct h4_sattr *sa, const uint32_t bm[2],
	       struct h4_attr *out);

/*
 * Open state (milestone W2).  One client ID and one open-owner per mount (the
 * whole library is one mount per process), created when the first file is
 * opened.  The open-owner sequence id is kept here: it must be strictly
 * sequential, so every operation that carries one holds the state lock from
 * building the request to reading the reply.
 */
#define H4_ACCESS_READ	1
#define H4_ACCESS_WRITE	2

enum h4_create_mode {
	H4_NOCREATE = 0,
	H4_CREATE_UNCHECKED,	/* open the file if it exists */
	H4_CREATE_GUARDED,	/* EEXIST if it exists (O_EXCL) */
};

struct h4_open_res {
	struct h4_stateid sid;
	uint32_t gen;		/* client generation; see h4_client_gen() */
	struct h4_attr obj;	/* attributes and handle of the file */
	struct h4_attr dir;	/* the parent directory, after a create */
};

/*
 * PUTFH dir, OPEN(name), GETFH, GETATTR [, PUTFH dir, GETATTR(dir)] and
 * OPEN_CONFIRM when the server asks for it.  @sa carries the attributes of a
 * created file and may be NULL for H4_NOCREATE.
 */
int h4_open(struct nfs_context *nfs, const uint8_t *dirfh, uint32_t dirfhlen,
	    const char *name, uint32_t access, enum h4_create_mode create,
	    const struct h4_sattr *sa, const uint32_t bm[2],
	    struct h4_open_res *res);

/*
 * Open state again for @fh, after the server forgot it (restart, expired
 * lease): OPEN with CLAIM_PREVIOUS, preceded by a new client ID if needed.
 * ENOTRECOVERABLE: the server refused the reclaim, open the file by name.
 */
int h4_reclaim(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	       uint32_t access, struct h4_open_res *res);

/* Did the last request of this thread fail because the server no longer knows
 * our client ID or stateids?  Then the open state has to be recovered. */
int h4_state_lost(void);
int h4_state_old(void);

/* Connect to @host and look up @export from the root; *@out has its file
 * handle and the attributes @bm. */
int h4_mount(struct nfs_context *nfs, const char *host, const char *export,
	     const uint32_t bm[2], struct h4_attr *out);

/* PUTFH, CLOSE.  A stateid of an older generation is already gone: success. */
int h4_close(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	     const struct h4_stateid *sid, uint32_t gen);

/* Changes whenever the client ID is re-established; a stateid from another
 * generation is dead. */
uint32_t h4_client_gen(void);

/* How a WRITE is to be (or was) stored. */
#define H4_UNSTABLE  0
#define H4_FILE_SYNC 1
#define H4_VERF_SIZE 8

/*
 * PUTFH, WRITE, GETATTR.  @sid NULL: the anonymous stateid.  Writes at most
 * @len bytes; *@written is what the server took.  *@committed says how it was
 * stored (H4_UNSTABLE: the server may still lose it, until a COMMIT returns
 * the same write verifier @verf as this WRITE).
 */
int h4_write(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	     const struct h4_stateid *sid, uint64_t offset, const void *data,
	     uint32_t len, int stable, const uint32_t bm[2], uint32_t *written,
	     int *committed, uint8_t verf[H4_VERF_SIZE], struct h4_attr *post);

/* PUTFH, COMMIT of the whole file: the write verifier of the server. */
int h4_commit(struct nfs_context *nfs, const uint8_t *fh, uint32_t fhlen,
	      uint8_t verf[H4_VERF_SIZE]);

/* Stop the lease renewal thread (unmount). */
void h4_state_shutdown(void);

#endif /* _HSI_NFS4_RPC_H_ */
