/* SPDX-License-Identifier: GPL-3.0-or-later */
/**
 * hsx_fuse_flush: close(2) of a file.  The data written through it must be
 * stable on the server, and an error is reported to the closing process.
 */
#include <errno.h>
#include "hsfs.h"
#include "hsx_fuse.h"
#include "log.h"

void hsx_fuse_flush(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
	struct hsfs_super *sb = fuse_req_userdata(req);
	struct hsfs_inode *hi;
	int err = 0;

	DEBUG_IN("ino = %lu", ino);
	hi = hsfs_ilookup(sb, (uint64_t)ino);
	if (hi && HSFS_HAS_NOP(sb, flush))
		err = HSFS_NOP(sb, flush, hi, fi ? fi->fh : 0);
	fuse_reply_err(req, err);
	DEBUG_OUT("err = %d", err);
}
