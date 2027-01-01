/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "nfs3.h"
#include "log.h"
#include "hsi_nfs3.h"

int hsi_nfs3_symlink(struct hsfs_inode *parent, struct hsfs_inode **new,
		     const char *link, const char *name)
{
	struct hsfs_super *sb = parent->sb;
	struct SYMLINK3args args;
	struct SYMLINK3res res;
	struct h3_rep rep;
	int st = 0, err = 0;

	DEBUG_IN("%s\n", "hsi_nfs3_symlink");

	memset(&res, 0, sizeof(res));
	memset(&args, 0, sizeof(args));

	hsi_nfs3_getfh3(parent, &args.where.dir);
	args.where.name = (char *)name;

	args.symlink.symlink_data = (char *)link;

	err = hsi_nfs3_call(sb, NFSPROC3_SYMLINK, &args, &res, &rep);
	if(err)
		goto out2;

	st = res.status;
	if(NFS3_OK != st){
		ERR("the proc of symlink failure:%d\n", st);
		err = hsi_nfs3_stat_to_errno(st);
		goto out1;
	}

	*new = hsi_nfs3_handle_create(sb,
		res.SYMLINK3res_u.resok.obj.handle_follows ?
			&res.SYMLINK3res_u.resok.obj.post_op_fh3_u.handle : NULL,
		res.SYMLINK3res_u.resok.obj_attributes.attributes_follow ?
			&res.SYMLINK3res_u.resok.obj_attributes.post_op_attr_u.attributes : NULL);
	if(IS_ERR(*new)){
		err = PTR_ERR(*new);
		*new = NULL;
	}
out1:
	hsi_nfs3_rep_free(&rep);
out2:
	DEBUG_OUT("with errno %d\n", err);
	return err;
}
