/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "hsi_nfs3.h"
#include "nfs3.h"
#include "acl.h"

/* See hsi_nfs3_getxattr.c: NFS_ACL needs a libnfs that has the client */
#ifdef HAVE_RPC_NFSACL3

#define NFS_ACL_DEFAULT_FLAG	0x1000

static struct nfsacl_ace *aces_from(const struct posix_acl *acl, int dflt)
{
	struct nfsacl_ace *v = calloc(acl->a_count ? acl->a_count : 1, sizeof(*v));
	unsigned int i;

	if (!v)
		return NULL;
	for (i = 0; i < acl->a_count; i++) {
		v[i].type = acl->a_entries[i].e_tag | (dflt ? NFS_ACL_DEFAULT_FLAG : 0);
		v[i].id = acl->a_entries[i].e_id;
		v[i].perm = acl->a_entries[i].e_perm;
	}
	return v;
}

int hsi_nfs3_setxattr(struct hsfs_inode *inode, const char *value, int type,
			size_t size)
{
	SETACL3args args;
	SETACL3res res;
	struct h3_rep rep;
	struct posix_acl *acl = NULL;
	struct posix_acl *alloc = NULL;
	struct posix_acl *dfacl = NULL;
	struct nfsacl_ace *aces = NULL, *daces = NULL;
	int error = 0;
	int mask = 0;

	DEBUG_IN("in ino: %lu, mask %d\n", inode->ino, mask);

	if (!inode->sb->acl_conn)
		return ENOTSUP;

	if (type == ACL_TYPE_ACCESS)
		mask |= NFS_ACLCNT | NFS_ACL;
	if (S_ISDIR(inode->i_mode))
		mask |= NFS_DFACLCNT | NFS_DFACL;

	memset(&args, 0, sizeof(args));
	memset(&res, 0, sizeof(res));

	acl = posix_acl_from_xattr(value, size);

	hsi_nfs3_getfh3(inode, &args.dir);
	args.mask = NFS_ACL;

	if (S_ISDIR(inode->i_mode)) {
		args.mask |= NFS_DFACL;
		switch (type) {
		case ACL_TYPE_ACCESS:
			if (hsi_nfs3_getxattr(inode, mask, &dfacl, type))
				goto fail;
			alloc = dfacl;
			break;
		case ACL_TYPE_DEFAULT:
			dfacl = acl;
			if (hsi_nfs3_getxattr(inode, mask, &acl, type))
				goto fail;
			alloc = acl;
			break;
		default:
			goto fail;
		}
	} else if (type != ACL_TYPE_ACCESS)
		goto fail;

	if (acl == NULL) {
		alloc = acl = posix_acl_from_mode(inode->i_mode);
		if (!alloc) {
			DEBUG("error in acl from mode\n");
			goto fail;
		}
	}

	aces = aces_from(acl, 0);
	if (!aces) {
		error = ENOMEM;
		goto fail;
	}
	args.ace_count = acl->a_count;
	args.ace.ace_len = acl->a_count;
	args.ace.ace_val = aces;

	if (dfacl) {
		daces = aces_from(dfacl, 1);
		if (!daces) {
			error = ENOMEM;
			goto fail;
		}
		args.default_ace_count = dfacl->a_count;
		args.default_ace.default_ace_len = dfacl->a_count;
		args.default_ace.default_ace_val = daces;
	}

	error = hsi_nfs3_acl_call(inode->sb, NFSACL3_SETACL, &args, &res, &rep);
	if (!error) {
		error = hsi_nfs3_stat_to_errno(res.status);
		hsi_nfs3_rep_free(&rep);
	}
fail:
	free(aces);
	free(daces);
	if (acl == alloc) {
		free(acl);
		return error;
	} else
		free(acl);
	free(alloc);
	DEBUG_OUT("error is %d\n", error);
	return error;
}

#else /* !HAVE_RPC_NFSACL3 */

int hsi_nfs3_setxattr(struct hsfs_inode *inode, const char *value, int type,
			size_t size)
{
	(void)inode; (void)value; (void)type; (void)size;
	return ENOTSUP;
}

#endif
