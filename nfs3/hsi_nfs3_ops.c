/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * This file is part of nfs-fuse, the FUSE implementation of NFS Client.
 *
 * The NFSv3 implementation of the protocol dispatch table.
 */
#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include "hsi_nfs3.h"
#include "hsfs_nfs_ops.h"

const struct hsfs_nfs_ops hsi_nfs3_ops = {
	.name		= "nfs3",
	.getattr	= hsi_nfs3_getattr,
	.lookup		= hsi_nfs3_lookup,
	.readlink	= hsi_nfs3_readlink,
	.access		= hsi_nfs3_access,
	.statfs		= hsi_nfs3_statfs,
	.readdir	= hsi_nfs3_readdir,
	.readdir_plus	= hsi_nfs3_readdir_plus,
	.read		= hsi_nfs3_read,
	.write		= hsi_nfs3_write,
	/* NFSv3 is stateless: no .open/.release */
	.create		= hsi_nfs3_create,
	.mkdir		= hsi_nfs3_mkdir,
	.mknod		= hsi_nfs3_mknod,
	.symlink	= hsi_nfs3_symlink,
	.link		= hsi_nfs3_link,
	.unlink		= hsi_nfs3_unlink,
	.rmdir		= hsi_nfs3_rmdir,
	.rename		= hsi_nfs3_rename,
	.getxattr	= hsi_nfs3_getxattr,
	.setxattr	= hsi_nfs3_setxattr,
};
