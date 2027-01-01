/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include "hsi_nfs3.h"

/*
 * NFS_ACL (the Solaris side protocol, program 100227) is only there when the
 * libnfs we are built with has a client for it (HAVE_RPC_NFSACL3, libnfs
 * master); otherwise ACLs are not supported.
 */
#ifdef HAVE_RPC_NFSACL3

int hsi_nfs3_getxattr(struct hsfs_inode *inode, u_int mask,
			struct posix_acl **pval , int type)
{
	struct GETACL3args args;
	struct GETACL3res res;
	struct h3_rep rep;
	struct nfsacl_ace *ace;
	unsigned int i, n;
	int err;

	DEBUG_IN("%s","");
	if (!inode->sb->acl_conn)
		return ENOTSUP;

	memset(&args, 0, sizeof(args));
	memset(&res, 0, sizeof(res));
	hsi_nfs3_getfh3(inode, &args.dir);
	args.mask = mask;

	err = hsi_nfs3_acl_call(inode->sb, NFSACL3_GETACL, &args, &res, &rep);
	if (err) {
		ERR("Call acl rpc failed");
		goto out;
	}
	if (NFS3_OK != res.status) {
		ERR("Obtain extern attribute failure : (%d) !", res.status);
		err = hsi_nfs3_stat_to_errno(res.status);
		hsi_nfs3_rep_free(&rep);
		goto out;
	}

	if (type == ACL_TYPE_DEFAULT) {
		ace = res.GETACL3res_u.resok.default_ace.default_ace_val;
		n = res.GETACL3res_u.resok.default_ace.default_ace_len;
	} else {
		ace = res.GETACL3res_u.resok.ace.ace_val;
		n = res.GETACL3res_u.resok.ace.ace_len;
	}

	*pval = posix_acl_alloc(n);
	if (*pval == NULL) {
		err = ENOMEM;
		ERR("Memory allocation failure !");
		hsi_nfs3_rep_free(&rep);
		goto out;
	}
	for (i = 0; i < (*pval)->a_count; i++) {
		(*pval)->a_entries[i].e_tag = ace[i].type & ~0x1000;
		(*pval)->a_entries[i].e_perm = ace[i].perm;
		(*pval)->a_entries[i].e_id = ace[i].id;
	}
	hsi_nfs3_rep_free(&rep);
out:
	DEBUG_OUT("%s","");
	return err;
}

#else /* !HAVE_RPC_NFSACL3 */

int hsi_nfs3_getxattr(struct hsfs_inode *inode, u_int mask,
			struct posix_acl **pval , int type)
{
	(void)inode; (void)mask; (void)pval; (void)type;
	return ENOTSUP;
}

#endif
