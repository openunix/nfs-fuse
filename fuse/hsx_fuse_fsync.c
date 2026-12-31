/* SPDX-License-Identifier: GPL-2.0-or-later */
/**
 * hsx_fuse_fsync: flush a file's data to stable storage on the server.
 */
#include <errno.h>
#include "hsfs.h"
#include "hsx_fuse.h"
#include "log.h"

void hsx_fuse_fsync(fuse_req_t req, fuse_ino_t ino, int datasync,
		    struct fuse_file_info *fi)
{
	struct hsfs_super *sb = fuse_req_userdata(req);
	struct hsfs_inode *hi = hsfs_ilookup(sb, (uint64_t)ino);
	int err;

	DEBUG_IN("ino = %lu, datasync = %d", ino, datasync);
	if (!hi) {
		fuse_reply_err(req, EIO);
		return;
	}
	err = HSFS_NOP(sb, fsync, hi, fi ? fi->fh : 0, datasync);
	fuse_reply_err(req, err);
	DEBUG_OUT("err = %d", err);
}
