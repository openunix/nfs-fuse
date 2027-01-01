/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <errno.h>
#include "hsi_nfs3.h"

static const struct {
	int nfs_err;
	int sys_err;
} nfs_errtbl[] = {
	{ NFS3_OK,              0               },
	{ NFS3ERR_PERM,         EPERM		},
	{ NFS3ERR_NOENT,	ENOENT		},
	{ NFS3ERR_IO,		EIO		},
	{ NFS3ERR_NXIO,		ENXIO          	},
	/*      { NFS3ERR_EAGAIN,       -EAGAIN         }, */
	{ NFS3ERR_ACCES,        EACCES		},
	{ NFS3ERR_EXIST,        EEXIST         	},
	{ NFS3ERR_XDEV,         EXDEV          	},
	{ NFS3ERR_NODEV,        ENODEV         	},
	{ NFS3ERR_NOTDIR,       ENOTDIR        	},
	{ NFS3ERR_ISDIR,        EISDIR         	},
	{ NFS3ERR_INVAL,        EINVAL         	},
	{ NFS3ERR_FBIG,         EFBIG          	},
	{ NFS3ERR_NOSPC,        ENOSPC         	},
	{ NFS3ERR_ROFS,         EROFS          	},
	{ NFS3ERR_MLINK,        EMLINK         	},
	{ NFS3ERR_NAMETOOLONG,  ENAMETOOLONG   	},
	{ NFS3ERR_NOTEMPTY,     ENOTEMPTY      	},
	{ NFS3ERR_DQUOT,        EDQUOT         	},
	{ NFS3ERR_STALE,        ESTALE         	},
	{ NFS3ERR_REMOTE,       EREMOTE        	},
#ifdef EWFLUSH
	{ NFS3ERR_WFLUSH,       EWFLUSH        	},
#endif
	/*
	   { NFS3ERR_BADHANDLE,  -EBADHANDLE     	},
	   { NFS3ERR_NOT_SYNC,   -ENOTSYNC       	},
	   { NFS3ERR_BAD_COOKIE, -EBADCOOKIE     	},
	   { NFS3ERR_NOTSUPP,    -ENOTSUPP       	},
	   { NFS3ERR_TOOSMALL,   -ETOOSMALL      	},
	   { NFS3ERR_SERVERFAULT,-EREMOTEIO      	},
	   { NFS3ERR_BADTYPE,    -EBADTYPE       	},
	   { NFS3ERR_JUKEBOX,    -EJUKEBOX       	},
	   */
	{ -1,                   EIO           	}
};

int hsi_nfs3_stat_to_errno(int stat)
{
	int i;
	for (i = 0; nfs_errtbl[i].nfs_err != -1; i++) {
		if (nfs_errtbl[i].nfs_err == stat)
			return nfs_errtbl[i].sys_err;
	}
	return nfs_errtbl[i].sys_err;
}

int hsi_nfs3_unlink(struct hsfs_inode *parent, const char *name)
{
	int ret = 0;
	int err = 0;
	struct hsfs_super *sb = parent->sb;
	diropargs3 args;
	struct REMOVE3res res;
	struct h3_rep rep;

	DEBUG_IN(" %s %lu", name, parent->ino);

	memset(&args, 0, sizeof(args));
	memset(&res, 0, sizeof(res));
	
	args.name = (char *)name;

	hsi_nfs3_getfh3(parent, &args.dir);

	err = hsi_nfs3_call(sb, NFSPROC3_REMOVE, &args, &res, &rep);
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
	DEBUG_OUT(" %s %lu errno:%d", name, parent->ino, err);
	return err;
}
