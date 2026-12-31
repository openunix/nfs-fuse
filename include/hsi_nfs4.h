/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * This file is part of nfs-fuse, the FUSE implementation of NFS Client.
 *
 * NFSv4 (minor version 0) protocol implementation.
 */
#ifndef _HSI_NFS4_H_
#define _HSI_NFS4_H_

#include "hsfs.h"
#include "hsfs_nfs.h"
#include "hsfs_nfs_ops.h"

struct nfs_context;

extern const struct hsfs_nfs_ops hsi_nfs4_ops;

/**
 * @brief Finish a mount whose libnfs context is already connected and mounted
 *
 * Selects the NFSv4 protocol for @sb, sets its defaults, and builds the root
 * inode from the root file handle.
 *
 * @param sb[in,out]	the super block to fill
 * @param nfs[in]	the mounted libnfs context (becomes sb->private)
 * @param rootfh[in]	root file handle
 * @param readmax[in]	server's maximum read size
 * @param writemax[in]	server's maximum write size
 *
 * @return 0 or a positive errno
 */
/* The server to reconnect to when the connection drops. */
void h4_set_server(const char *host);

/**
 * Connect to the server and look up the export.
 * @param nfs[in]	a libnfs context from nfs_init_context()
 * @param root[out]	file handle of the export
 * @param fattr[out]	its attributes
 *
 * @return 0 or a positive errno
 */
int hsi_nfs4_mount(struct nfs_context *nfs, const char *host,
		   const char *export, struct nfs_fh *root,
		   struct nfs_fattr *fattr);

int hsi_nfs4_fill_super(struct hsfs_super *sb, struct nfs_context *nfs,
			const struct nfs_fh *rootfh, uint64_t readmax,
			uint64_t writemax);

/** Stop the background state (lease renewal) of the NFSv4 mount. */
void hsi_nfs4_shutdown(void);

#endif /* _HSI_NFS4_H_ */
