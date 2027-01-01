/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>
#include "hsi_nfs3.h"
#include "log.h"
#include "hsi_nfs3_rpc.h"

int hsi_nfs3_pathconf(struct hsfs_inode *inode)
{
	struct hsfs_super *sb = inode->sb;
	struct h3_rep rep;
	PATHCONF3args args;
	PATHCONF3res res;
	int ret = 0;

	DEBUG_IN("ino: %lu.", inode->ino);

	memset(&args, 0, sizeof(args));

	hsi_nfs3_getfh3(inode, &args.object);
	ret = hsi_nfs3_call(sb, NFSPROC3_PATHCONF, &args, &res, &rep);

	if (ret)
		goto out;

	if (res.status != 0) {
		ERR("Got error when calling PATHCONF: %d.", res.status);
		ret = hsi_nfs3_stat_to_errno(res.status);
		goto fres;
	}

	sb->namlen = res.PATHCONF3res_u.resok.name_max;

	/* We don't need to update inode here */

/* 	pattr = &res.pathconf3res_u.resok.obj_attributes; */
/* 	if (pattr->present) { */
/* /\* 		memcpy(&sb->root->attr, &pattr->post_op_attr_u.attributes, *\/ */
/* /\* 			sizeof(fattr3)); *\/ */
/* 	} */
fres:
	hsi_nfs3_rep_free(&rep);
out:
	DEBUG_OUT("(%d, %d)", ret, sb->namlen);

	return ret;
}
