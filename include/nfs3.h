/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The NFSv3 and MOUNT protocol types.  They come from the installed libnfs
 * headers (like the NFSv4 types in nfs4/hsi_nfs4_rpc.c), nothing is generated.
 */
#ifndef _HSFS_NFS3_TYPES_H_
#define _HSFS_NFS3_TYPES_H_

#include <nfsc/libnfs-zdr.h>
#include <nfsc/libnfs.h>
#include <nfsc/libnfs-raw.h>
#include <nfsc/libnfs-raw-nfs.h>
#include <nfsc/libnfs-raw-mount.h>

/* Names used by the code that was written for the rpcgen types */
#define NFSPROC3_NULL		NFS3_NULL
#define NFSPROC3_GETATTR	NFS3_GETATTR
#define NFSPROC3_SETATTR	NFS3_SETATTR
#define NFSPROC3_LOOKUP		NFS3_LOOKUP
#define NFSPROC3_ACCESS		NFS3_ACCESS
#define NFSPROC3_READLINK	NFS3_READLINK
#define NFSPROC3_READ		NFS3_READ
#define NFSPROC3_WRITE		NFS3_WRITE
#define NFSPROC3_CREATE		NFS3_CREATE
#define NFSPROC3_MKDIR		NFS3_MKDIR
#define NFSPROC3_SYMLINK	NFS3_SYMLINK
#define NFSPROC3_MKNOD		NFS3_MKNOD
#define NFSPROC3_REMOVE		NFS3_REMOVE
#define NFSPROC3_RMDIR		NFS3_RMDIR
#define NFSPROC3_RENAME		NFS3_RENAME
#define NFSPROC3_LINK		NFS3_LINK
#define NFSPROC3_READDIR	NFS3_READDIR
#define NFSPROC3_READDIRPLUS	NFS3_READDIRPLUS
#define NFSPROC3_FSSTAT		NFS3_FSSTAT
#define NFSPROC3_FSINFO		NFS3_FSINFO
#define NFSPROC3_PATHCONF	NFS3_PATHCONF
#define NFSPROC3_COMMIT		NFS3_COMMIT

#endif
