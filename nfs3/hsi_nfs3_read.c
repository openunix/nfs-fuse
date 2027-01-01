/* SPDX-License-Identifier: GPL-2.0-or-later */
/*hsi_nfs3_read.c*/

#include <errno.h>
#include "hsi_nfs3.h"
#include "log.h"

int hsi_nfs3_read(struct hsfs_rw_info* rinfo)
{
	struct hsfs_super *sb = rinfo->inode->sb;
	struct READ3args args;
	uint32_t count = 0;
	int eof = 0, nfsstat = 0;
	int err = 0;

	DEBUG_IN("offset 0x%x size 0x%x", (unsigned int)rinfo->rw_off,
		(unsigned int)rinfo->rw_size);
	memset(&args, 0, sizeof(args));

	hsi_nfs3_getfh3(rinfo->inode, &args.file);

	args.offset = rinfo->rw_off;
	args.count = rinfo->rw_size;

	/* The data is received straight into the caller's buffer */
	err = hsi_nfs3_call_read(sb, &args, rinfo->data.data_val, &count,
				 &eof, &nfsstat);
	if (err)
		goto out;

	err = hsi_nfs3_stat_to_errno(nfsstat);
	if(!err){
		DEBUG("hsi_nfs3_read 0x%x done eof: %d", count, eof);
		rinfo->data.data_len = count;
		rinfo->ret_count = count;
		rinfo->eof = eof;
	}else{
		ERR("hsi_nfs3_read failure: %d", err);
	}

out:
	DEBUG_OUT("err %d", err);
	return err;
}
