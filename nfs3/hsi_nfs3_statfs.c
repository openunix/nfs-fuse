/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <string.h>
#include "hsi_nfs3.h"
#include "hsi_nfs3_rpc.h"

int hsi_nfs3_statfs (struct hsfs_inode *inode)
{ 
	struct hsfs_super *sb = inode->sb;
	struct h3_rep rep;
	FSSTAT3args args;
	FSSTAT3res res;
	FSSTAT3resok resok;
	int st = 0;

	memset (&args, 0, sizeof(args));
	memset (&resok, 0, sizeof(resok));

	hsi_nfs3_getfh3(inode, &args.fsroot);

	DEBUG_IN("I(%p:%lu)", inode, inode->ino);

	st = hsi_nfs3_call (sb, NFSPROC3_FSSTAT, &args, &res, &rep);
	if (st)	
		goto out;

	st = res.status;
	if (NFS3_OK != st){

		st = hsi_nfs3_stat_to_errno (st);
		ERR ("rpc request failed: %d\n",st);
		hsi_nfs3_rep_free(&rep);
		goto out;
	}
	resok = res.FSSTAT3res_u.resok;
	inode->sb->tbytes = resok.tbytes;
	inode->sb->fbytes = resok.fbytes;
	inode->sb->abytes = resok.abytes;
	inode->sb->tfiles = resok.tfiles;
	inode->sb->ffiles = resok.ffiles;
	inode->sb->afiles = resok.afiles;
	hsi_nfs3_rep_free(&rep);
out:	
	DEBUG_OUT ("(%d)",st);
	return st;

}
