/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * XDR description of the NFS_ACL side protocol (RPC program 100227), version
 * 3, which carries POSIX-draft ACLs next to NFS version 3.  Written for
 * nfs-fuse from the protocol as Linux (fs/nfs_common/nfsacl.c) and other
 * implementations use it on the wire: the names, numbers and layouts are the
 * protocol.  Only version 3 is described.
 */

%#include "nfs3.h"

const NFS_ACL_MAX_ENTRIES = 1024;

typedef int uid;
typedef unsigned short o_mode;

/* one ACL entry */
struct aclent {
	int type;		/* NA_* entry type */
	uid id;			/* user or group id (for NA_USER, NA_GROUP) */
	o_mode perm;		/* NA_READ | NA_WRITE | NA_EXEC */
};

/* values of aclent.type */
const NA_USER_OBJ = 0x1;
const NA_USER = 0x2;
const NA_GROUP_OBJ = 0x4;
const NA_GROUP = 0x8;
const NA_CLASS_OBJ = 0x10;	/* the mask entry */
const NA_OTHER_OBJ = 0x20;
const NA_ACL_DEFAULT = 0x1000;	/* or-ed in for entries of the default ACL */

/* values of aclent.perm */
const NA_READ = 0x4;
const NA_WRITE = 0x2;
const NA_EXEC = 0x1;

/* the access ACL and the default ACL of an object */
struct secattr {
	u_int mask;		/* which of the NA_* fields below are valid */
	int aclcnt;
	aclent aclent<NFS_ACL_MAX_ENTRIES>;
	int dfaclcnt;
	aclent dfaclent<NFS_ACL_MAX_ENTRIES>;
};

/* bits of secattr.mask and of the mask in a GETACL request */
const NA_ACL = 0x1;
const NA_ACLCNT = 0x2;
const NA_DFACL = 0x4;
const NA_DFACLCNT = 0x8;

struct GETACL3args {
	nfs_fh3 fh;
	u_int mask;
};

struct GETACL3resok {
	post_op_attr attr;
	secattr acl;
};

struct GETACL3resfail {
	post_op_attr attr;
};

union GETACL3res switch (nfsstat3 status) {
case NFS3_OK:
	GETACL3resok resok;
default:
	GETACL3resfail resfail;
};

struct SETACL3args {
	nfs_fh3 fh;
	secattr acl;
};

struct SETACL3resok {
	post_op_attr attr;
};

struct SETACL3resfail {
	post_op_attr attr;
};

union SETACL3res switch (nfsstat3 status) {
case NFS3_OK:
	SETACL3resok resok;
default:
	SETACL3resfail resfail;
};

struct GETXATTRDIR3args {
	nfs_fh3 fh;
	bool create;
};

struct GETXATTRDIR3resok {
	nfs_fh3 fh;
	post_op_attr attr;
};

union GETXATTRDIR3res switch (nfsstat3 status) {
case NFS3_OK:
	GETXATTRDIR3resok resok;
default:
	void;
};

/* the service shares the port of the NFS server */
const NFS_ACL_PORT = 2049;

program NFS_ACL_PROGRAM {
	version NFS_ACL_V3 {
		void ACLPROC3_NULL(void) = 0;
		GETACL3res ACLPROC3_GETACL(GETACL3args) = 1;
		SETACL3res ACLPROC3_SETACL(SETACL3args) = 2;
		GETXATTRDIR3res ACLPROC3_GETXATTRDIR(GETXATTRDIR3args) = 3;
	} = 3;
} = 100227;
