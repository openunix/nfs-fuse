/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * NFSv3 over libnfs: the RPC transport of the NFSv3 client.
 *
 * Only libnfs' public API is used.  A request is queued, the caller polls
 * and runs libnfs' event loop until the reply is there (one request in flight
 * per connection, like the NFSv4 client), and the decoded reply is copied
 * out inside the callback: libnfs frees it when the callback returns.  The
 * copy is made by encoding the reply again into a buffer and decoding it into
 * memory owned by the caller (struct h3_rep), which keeps the operation files
 * free of any knowledge of libnfs' memory rules.
 */
#ifndef _HSFS_NFS3_RPC_H_
#define _HSFS_NFS3_RPC_H_

#include <stddef.h>
#include <stdint.h>
#include "nfs3.h"

struct hsfs_super;
struct h3_conn;

/* Memory of a decoded reply; release with hsi_nfs3_rep_free() */
struct h3_rep {
	ZDR	z;
	char	*buf;	/* libnfs decodes strings and opaques in place */
};

/* Open a connection to program/version of host.  With port 0, ask portmap. */
int hsi_nfs3_conn_open(struct h3_conn **c, const char *host, int port,
		       int program, int version, int timeo_ds);
void hsi_nfs3_conn_close(struct h3_conn *c);
int hsi_nfs3_conn_null(struct h3_conn *c);

/*
 * Call NFSv3 procedure @proc (NFS3_*) on the NFS connection of @sb.  @args is
 * the libnfs argument structure of the procedure, @res its reply structure
 * (e.g. GETATTR3args / GETATTR3res), valid until hsi_nfs3_rep_free(@rep).
 * Returns 0 or a positive errno; the NFS status is in the reply.
 */
int hsi_nfs3_call(struct hsfs_super *sb, int proc, void *args, void *res,
		  struct h3_rep *rep);
void hsi_nfs3_rep_free(struct h3_rep *rep);

/* READ straight into @buf; *@count bytes, *@eof, the NFS status in *@nfsstat. */
int hsi_nfs3_call_read(struct hsfs_super *sb, struct READ3args *args,
		       void *buf, uint32_t *count, int *eof, int *nfsstat);

#ifdef HAVE_RPC_NFSACL3
int hsi_nfs3_acl_call(struct hsfs_super *sb, int proc, void *args, void *res,
		      struct h3_rep *rep);
#endif

/* MOUNT protocol: root file handle of @dirpath; @fh is malloc()ed. */
void hsi_nfs3_conn_set_retrans(struct h3_conn *c, int retrans);
int hsi_nfs3_mnt(const char *host, int port, int timeo_ds, const char *dirpath,
		 uint8_t **fh, uint32_t *fhlen, int *status);
void hsi_nfs3_umnt(const char *host, int port, int timeo_ds,
		   const char *dirpath);

#endif
