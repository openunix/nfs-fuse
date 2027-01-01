/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <hsfs/err.h>
#include "hsi_nfs3.h"

struct hsfs_inode *hsi_nfs3_handle_create(struct hsfs_super *sb,
		const nfs_fh3 *nfh, const fattr3 *attr)
{
	struct nfs_fattr fattr;
	struct nfs_fh fh;

	nfs_init_fattr(&fattr);
	if (attr)
		hsi_nfs3_fattr2fattr((struct fattr3 *)attr, &fattr);

	/* Actually, we should do lookup here..... */
	if (!nfh)
		return ERR_PTR(ENOENT);
	
	nfs_copy_fh3(&fh, nfh->data.data_len, nfh->data.data_val);

	return hsi_nfs_fhget(sb, &fh, &fattr);
}

int hsi_nfs3_mkdir (struct hsfs_inode *parent, struct hsfs_inode **new,
	       		const char *name, mode_t mode)
{
	struct hsfs_super *sb = parent->sb;
	int err = 0;
	MKDIR3args argp;
	MKDIR3res clnt_res;
	struct h3_rep rep;
	
	DEBUG_IN(" ino: %lu.\n", parent->ino);
	memset(&argp, 0, sizeof(argp));
	memset(&clnt_res, 0, sizeof(clnt_res));

	hsi_nfs3_getfh3(parent, &argp.where.dir);

	argp.where.name = (char *)name;
	argp.attributes.mode.set_it = 1;
	argp.attributes.mode.set_mode3_u.mode = mode&0xfff;
		
	err = hsi_nfs3_call(sb, NFSPROC3_MKDIR, &argp, &clnt_res, &rep);
	if (err) {	/*RPC error*/
		*new = NULL;
		goto out;
	}
	if (0 != clnt_res.status) {	/*RPC is OK, nfs error*/
		*new = NULL;
		err = hsi_nfs3_stat_to_errno(clnt_res.status);
		goto outfree;
	}

	*new = hsi_nfs3_handle_create(sb,
		clnt_res.MKDIR3res_u.resok.obj.handle_follows ?
			&clnt_res.MKDIR3res_u.resok.obj.post_op_fh3_u.handle : NULL,
		clnt_res.MKDIR3res_u.resok.obj_attributes.attributes_follow ?
			&clnt_res.MKDIR3res_u.resok.obj_attributes.post_op_attr_u.attributes : NULL);
	if(IS_ERR(*new)){
		err = PTR_ERR(*new);
		*new = NULL;
	}

outfree:
	hsi_nfs3_rep_free(&rep);
out:
	DEBUG_OUT(" out, errno:%d\n", err);
	return err;
};
