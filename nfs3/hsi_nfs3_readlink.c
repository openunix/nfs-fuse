/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * hsi_nfs3_readlink
 * xuehaitao
 * 2012.9.6
 */

#include <stdlib.h>
#include <string.h>
#include "nfs3.h"
#include "hsi_nfs3.h"
#include "log.h"


int hsi_nfs3_readlink(struct hsfs_inode *inode, char **link)
{
	struct READLINK3args args;
	struct READLINK3res res;
	struct h3_rep rep;
	int st = 0, err = 0;
	int len = 0;

	memset(&res, 0, sizeof(res));
	memset(&args, 0, sizeof(args));

	hsi_nfs3_getfh3(inode, &args.symlink);

	DEBUG_IN("%s\n", "hsi_nfs3_readlink");

	err = hsi_nfs3_call(inode->sb, NFSPROC3_READLINK, &args, &res, &rep);

	if(err)
		goto out2;

	st = res.status;
	if(NFS3_OK != st){
		ERR("the proc of readlink is failed %d\n", st);
		err = hsi_nfs3_stat_to_errno(st);
		goto out1;
	}
	len = strlen(res.READLINK3res_u.resok.data);
	*link = (char *)malloc(len+1);
	if((*link) == NULL){
		goto out1;
	}
	strcpy(*link, res.READLINK3res_u.resok.data);
out1:
	hsi_nfs3_rep_free(&rep);
out2:
	DEBUG_OUT("with errno.%d\n", err);
	return err;
}

