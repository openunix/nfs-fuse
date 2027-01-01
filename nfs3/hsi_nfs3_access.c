/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 */

#include "hsi_nfs3.h"
#include "log.h"
#include "nfs3.h"

#define FULL_ACCESS (ACCESS3_READ | ACCESS3_LOOKUP | ACCESS3_MODIFY \
		| ACCESS3_EXTEND | ACCESS3_DELETE |ACCESS3_EXECUTE )

int hsi_nfs3_access(struct hsfs_inode *hi, int mask)
{

	struct ACCESS3args args;
	struct ACCESS3res res;
	struct h3_rep rep;
	int status = 0;

	DEBUG_IN("MASK = %d", mask);

	memset(&args, 0, sizeof(args));
	memset(&res, 0, sizeof(res));

	hsi_nfs3_getfh3(hi, &args.object);

	args.access = mask & FULL_ACCESS;

	status = hsi_nfs3_call(hi->sb, NFSPROC3_ACCESS, &args, &res, &rep);
	if (status)
		goto out;
	
	status = hsi_nfs3_stat_to_errno(res.status);
	hsi_nfs3_rep_free(&rep);
out:
	DEBUG_OUT("Out of hsi_nfs3_access, with STATUS = %d", status);
	return status;
}
