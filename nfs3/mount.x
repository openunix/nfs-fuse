/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * XDR description of the MOUNT protocol (RPC program 100005), versions 1, 2
 * and 3.  Written for nfs-fuse from the wire format published in RFC 1094
 * (appendix A, versions 1 and 2) and RFC 1813 (appendix I, version 3).
 * Only names, numbers and layouts are taken from there; they are the
 * protocol.
 */

const MNTPATHLEN = 1024;	/* longest path in a request */
const MNTNAMLEN = 255;		/* longest host or group name */
const FHSIZE = 32;		/* size of a version 1 and 2 file handle */
const FHSIZE3 = 64;		/* largest version 3 file handle */

typedef opaque fhandle[FHSIZE];
typedef opaque fhandle3<FHSIZE3>;
typedef string dirpath<MNTPATHLEN>;
typedef string name<MNTNAMLEN>;

/* version 1 and 2 answer to MNT: a status, and a handle if it is 0 */
union fhstatus switch (unsigned fhs_status) {
case 0:
	fhandle fhs_fhandle;
default:
	void;
};

/* list of the clients that have mounted something (DUMP) */
typedef struct mountbody *mountlist;
struct mountbody {
	name ml_hostname;
	dirpath ml_directory;
	mountlist ml_next;
};

/* list of the exports and of the groups allowed to use each (EXPORT) */
typedef struct groupnode *groups;
struct groupnode {
	name gr_name;
	groups gr_next;
};

typedef struct exportnode *exports;
struct exportnode {
	dirpath ex_dir;
	groups ex_groups;
	exports ex_next;
};

/* version 2: POSIX pathconf values of an export */
struct ppathcnf {
	int pc_link_max;
	short pc_max_canon;
	short pc_max_input;
	short pc_name_max;
	short pc_path_max;
	short pc_pipe_buf;
	u_char pc_vdisable;
	char pc_xxx;		/* padding */
	short pc_mask[2];	/* which of the values are valid */
};

/* version 3 status codes; most are the matching errno numbers */
enum mountstat3 {
	MNT_OK = 0,
	MNT3ERR_PERM = 1,
	MNT3ERR_NOENT = 2,
	MNT3ERR_IO = 5,
	MNT3ERR_ACCES = 13,
	MNT3ERR_NOTDIR = 20,
	MNT3ERR_INVAL = 22,
	MNT3ERR_NAMETOOLONG = 63,
	MNT3ERR_NOTSUPP = 10004,
	MNT3ERR_SERVERFAULT = 10006
};

/* version 3 answer to MNT: the handle and the usable auth flavors */
struct mountres3_ok {
	fhandle3 fhandle;
	int auth_flavors<>;
};

union mountres3 switch (mountstat3 fhs_status) {
case MNT_OK:
	mountres3_ok mountinfo;
default:
	void;
};

program MOUNTPROG {
	version MOUNTVERS {
		void MOUNTPROC_NULL(void) = 0;
		fhstatus MOUNTPROC_MNT(dirpath) = 1;
		mountlist MOUNTPROC_DUMP(void) = 2;
		void MOUNTPROC_UMNT(dirpath) = 3;
		void MOUNTPROC_UMNTALL(void) = 4;
		exports MOUNTPROC_EXPORT(void) = 5;
		exports MOUNTPROC_EXPORTALL(void) = 6;
	} = 1;
	version MOUNTVERS_POSIX {
		void MOUNTPROC_NULL(void) = 0;
		fhstatus MOUNTPROC_MNT(dirpath) = 1;
		mountlist MOUNTPROC_DUMP(void) = 2;
		void MOUNTPROC_UMNT(dirpath) = 3;
		void MOUNTPROC_UMNTALL(void) = 4;
		exports MOUNTPROC_EXPORT(void) = 5;
		exports MOUNTPROC_EXPORTALL(void) = 6;
		ppathcnf MOUNTPROC_PATHCONF(dirpath) = 7;
	} = 2;
	version MOUNTVERS_NFSV3 {
		void MOUNTPROC3_NULL(void) = 0;
		mountres3 MOUNTPROC3_MNT(dirpath) = 1;
		mountlist MOUNTPROC3_DUMP(void) = 2;
		void MOUNTPROC3_UMNT(dirpath) = 3;
		void MOUNTPROC3_UMNTALL(void) = 4;
		exports MOUNTPROC3_EXPORT(void) = 5;
	} = 3;
} = 100005;
