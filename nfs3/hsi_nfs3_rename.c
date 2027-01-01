/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "hsi_nfs3.h"

int hsi_nfs3_rename(struct hsfs_inode *parent, const char *name,
		struct hsfs_inode *newparent, const char *newname)
{
	int ret = 0;
	int err = 0;
	struct hsfs_super *sb = parent->sb;
	RENAME3args args;
	RENAME3res res;
	struct h3_rep rep;

	DEBUG_IN(" %s to %s", name, newname);

	memset(&args, 0, sizeof(args));
	memset(&res, 0, sizeof(res));

	hsi_nfs3_getfh3(parent, &args.from.dir);
	hsi_nfs3_getfh3(newparent, &args.to.dir);

	args.from.name = (char *)name;
	args.to.name = (char *)newname;

	err = hsi_nfs3_call(sb, NFSPROC3_RENAME, &args, &res, &rep);
	if (err)
		goto out1;

	ret = res.status;
	if (NFS3_OK != ret) {
		ERR("Call NFS3 Server failure:(%d).\n", ret);
		err = hsi_nfs3_stat_to_errno(ret);
		goto out2;
	}
out2:
	hsi_nfs3_rep_free(&rep);
out1:
	DEBUG_OUT(" %s to %s errno:%d", name, newname, err);
	return err;
}
