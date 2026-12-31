/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <errno.h>
#include "hsfs.h"
#include "hsx_fuse.h"
#include "hsi_nfs3.h"
#include "log.h"

void hsx_fuse_create(fuse_req_t req, fuse_ino_t parent, const char *name,
		     mode_t mode, struct fuse_file_info *fi)
{
	struct hsfs_inode *hi = NULL;
	struct hsfs_inode *newhi = NULL;
	struct hsfs_super *hs = NULL;
	struct fuse_ctx * fc = NULL;
	struct fuse_entry_param e;
	int mymode = 0;
	int err =0;
	
	DEBUG_IN("INO = %lu, MODE = %d", parent, mode);
	
	hs = fuse_req_userdata(req);
	if (NULL == hs) {
		ERR("%s", "Getting hsfs_super fail!");
		err = EIO;
		goto out;
	}
	hi = hsfs_ilookup(hs, (uint64_t)parent);
	if (NULL == hi) {
		ERR("%s", "Getting hsfs_inode fail!");
		err = EIO;
		goto out;
	}
	hsx_fuse_set_caller(req);
	fc = (struct fuse_ctx *) fuse_req_ctx(req);
	if (NULL == fc) {
		ERR("%s", "Getting fuse_ctx fail!");
		goto out;
	}

	hi->i_uid = fc->uid;
	hi->i_gid = fc->gid;
	if (HSFS_HAS_NOP(hi->sb, create_open)) {
		/* NFSv4: OPEN(CREATE) creates and opens in one step */
		uint64_t fh = 0;

		err = hi->sb->nops->create_open(hi, &newhi, name,
						mode & 07777, fi->flags, &fh);
		if (err) {
			fuse_reply_err(req, err);
			goto out;
		}
		fi->fh = fh;
		goto reply;
	}
	mymode = (mode & S_IRWXO) | ((mode & S_IRWXG)) 
			| (mode & S_IRWXU);//identify the file mode
	if (fi->flags & O_EXCL) {
		mymode |= 0x2 << 16;
	} else if (fi->flags & O_TRUNC) {
		mymode |= 0x1 << 16;
	} else {
		mymode |= 0x0;
	}

	err = HSFS_NOP(hi->sb, create, hi, &newhi, name, mymode);
	if (err) {
		fuse_reply_err(req, err);
		goto out;
	}

	if (newhi == NULL){
		err = ENOMEM;
		fuse_reply_err(req, err);
		goto out;
	}

reply:
	/* Every entry reply counts one lookup the kernel will forget later.
	 * The inode may be an old one (same file handle), so add, not set. */
	hsx_fuse_ref_inc(newhi, 1);
	hsx_silly_open(newhi);

	hsx_fuse_fill_reply(newhi, &e);
	fuse_reply_create(req, &e, fi);

out:
	DEBUG_OUT("Out of hsx_fuse_create, With ERRNO = %d", err);
}
