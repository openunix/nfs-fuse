/* SPDX-License-Identifier: GPL-2.0-or-later */
/*hsi_nfs3_write.c*/

#include <errno.h>
#include "hsi_nfs3.h"
#include "log.h"

int hsi_nfs3_write(struct hsfs_rw_info* winfo)
{
	struct hsfs_super *sb = winfo->inode->sb;
	struct WRITE3args args;
	struct WRITE3res res;
	struct WRITE3resok *resok = NULL;
	struct h3_rep rep;
	int err = 0;

	DEBUG_IN("offset 0x%x size 0x%x", (unsigned int)winfo->rw_off,
		(unsigned int)winfo->rw_size);
	memset(&args, 0, sizeof(args));
	memset(&res, 0, sizeof(res));

	hsi_nfs3_getfh3(winfo->inode, &args.file);
	
	args.data.data_len = winfo->data.data_len;
	args.data.data_val = winfo->data.data_val;
	args.offset = winfo->rw_off;
	args.count = winfo->rw_size;
	/*
	 * Always FILE_SYNC: we keep no log of unstable data to resend if the
	 * server's write verifier changes (a reboot), and nothing sends COMMIT,
	 * so an UNSTABLE write could be lost silently.  fsync and close then
	 * have nothing left to commit.
	 */
	args.stable = FILE_SYNC;

	err = hsi_nfs3_call(sb, NFSPROC3_WRITE, &args, &res, &rep);
	if(err)
		goto out;

	err = hsi_nfs3_stat_to_errno(res.status);
	if(!err){
		resok = &res.WRITE3res_u.resok;
		winfo->ret_count = resok->count;
		DEBUG("hsi_nfs3_write 0x%x done", resok->count);
		DEBUG("resok->file_wcc.after.attributes_follow: %d", 
			resok->file_wcc.after.attributes_follow);
/* 		if(resok->file_wcc.after.attributes_follow) */
/* 			memcpy(&winfo->inode->attr, */
/* 				&resok->file_wcc.after.post_op_attr_u.attributes, */
/* 				sizeof(fattr3)); */
	}else{
		ERR("hsi_nfs3_write failure: %d", err);
		DEBUG("res.WRITE3res_u.resfail.file_wcc.after.attributes_follow: %d", 
			res.WRITE3res_u.resfail.file_wcc.after.attributes_follow);
/* 		if(res.WRITE3res_u.resfail.file_wcc.after.attributes_follow) */
/* 			memcpy(&winfo->inode->attr, */
/* 				&res.write3res_u.resfail.after.post_op_attr_u.attributes, */
/* 				sizeof(fattr3)); */
	}

	hsi_nfs3_rep_free(&rep);

out:
	DEBUG_OUT("err %d", err);
	return err;
}
