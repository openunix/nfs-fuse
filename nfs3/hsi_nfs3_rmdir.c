/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "hsi_nfs3.h"

int hsi_nfs3_rmdir (struct hsfs_inode *parent, const char *name)
{
	struct hsfs_super *sb = parent->sb;
	int err = 0;
	diropargs3 argp;
	struct RMDIR3res clnt_res;
	struct h3_rep rep;

	DEBUG_IN(" ino:%lu.\n", parent->ino);

	memset (&argp, 0, sizeof(argp));
	memset (&clnt_res, 0, sizeof(clnt_res));
	
	hsi_nfs3_getfh3(parent, &argp.dir);

	argp.name = (char *) name;
		
	err = hsi_nfs3_call(sb, NFSPROC3_RMDIR, &argp, &clnt_res, &rep);
		
	if (0 != err)
		goto out;
	
	err = hsi_nfs3_stat_to_errno(clnt_res.status); 	/*nfs error.*/
	hsi_nfs3_rep_free(&rep);
out:
	DEBUG_OUT(" out, errno is(%d)\n", err);
	return err;
};
