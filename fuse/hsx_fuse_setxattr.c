/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "hsi_nfs3.h"
#include "hsx_fuse.h"
#include "acl.h"


void hsx_fuse_setxattr(fuse_req_t req, fuse_ino_t ino, const char *name, const
			char *value, size_t size, int flags _U_)
{
	struct hsfs_inode *hi = NULL;
	struct hsfs_super *sb = NULL;
	int type = 0;
	int err = 0;

	DEBUG_IN(" ino %lu.\n", ino);
	/* Reply exactly once: a second reply uses a request libfuse has already
	 * freed, which corrupts its state (hung or crashed mount). */
	if ((sb = fuse_req_userdata(req)) == NULL) {
		ERR("ERR in fuse_req_userdata");
		err = EIO;
		goto out;
	}

	if ((hi = hsfs_ilookup(sb, ino)) == NULL) {
		ERR("ERR in hsfs_ilookup");
		err = ENOENT;
		goto out;
	}

	if (strcmp(name, POSIX_ACL_XATTR_ACCESS) == 0)
		type = ACL_TYPE_ACCESS;
	else if (strcmp(name, POSIX_ACL_XATTR_DEFAULT) == 0)
		type = ACL_TYPE_DEFAULT;
	else {
		err = ENOTSUP;	/* only POSIX ACLs are supported */
		goto out;
	}

	err = HSFS_NOP(hi->sb, setxattr, hi, value, type, size);

out:
	DEBUG_OUT("out,err: %d\n",err);
	fuse_reply_err(req, err);
	return;
}
