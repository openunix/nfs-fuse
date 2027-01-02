/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * This file is part of nfs-fuse, the FUSE implementation of NFS Client.
 *
 * The NFSv3 operations, the mount code and the protocol dispatch table.
 * The libnfs transport is in hsfs_nfs3_rpc.c.
 */
#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

#include "hsi_nfs3.h"
#include "log.h"
#include "nfs3.h"
#include "hsfs.h"
#include <errno.h>
#include "../fuse/fuse_misc.h"
#include <string.h>
#include <stdio.h>
#include "hsfs_nfs3_rpc.h"
#include <stdlib.h>
#include <unistd.h>
#include <hsfs/err.h>
#include <netdb.h>
#include <ctype.h>
#include <time.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <mntent.h>
#include "utils/mount/parse_dev.h"
#include "conn.h"
#include "xcommon.h"
#include "fstab.h"
#include "acl.h"
#include "hsfs_nfs_ops.h"

static int nfs3_inode_commit(struct hsfs_inode *inode);

/* ---- from hsi_nfs3_access.c ---- */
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

/* ---- from hsi_nfs3_create.c ---- */
#define FULL_MODE (S_IRWXU | S_IRWXG | S_IRWXO)

/*
 * New objects belong to the user who asked for them, not to the single
 * credential all our requests are sent with (the server lets root set the
 * owner).  In a directory with the setgid bit the group is the directory's:
 * leave it to the server then.
 */
static void h3_caller_owner(struct sattr3 *sa, const struct hsfs_inode *parent)
{
	sa->uid.set_it = 1;
	sa->uid.set_uid3_u.uid = hsfs_caller.uid;
	if (!(parent->i_mode & S_ISGID)) {
		sa->gid.set_it = 1;
		sa->gid.set_gid3_u.gid = hsfs_caller.gid;
	}
}

int hsi_nfs3_create(struct hsfs_inode *hi, struct hsfs_inode **new,
		const char *name, mode_t mode)
{
	struct hsfs_super *sb = hi->sb;
	struct CREATE3args args;
	struct CREATE3res res;
	struct h3_rep rep;
	mode_t cmode = mode & 0xF0000;
	mode_t fmode = mode & FULL_MODE;
	int status = 0;

	DEBUG_IN("MODE = %d", mode);
	
	memset(&args, 0, sizeof(args));
	memset(&res, 0, sizeof(res));

	hsi_nfs3_getfh3(hi, &args.where.dir);
	args.where.name = (char *)name;

	args.how.mode = cmode >> 16;
	if (EXCLUSIVE == args.how.mode) {
		memcpy(args.how.createhow3_u.verf, &hi->ino, NFS3_CREATEVERFSIZE);
	} else {
		struct sattr3 sattr;
		memset(&sattr, 0, sizeof(struct sattr3));
		sattr.mode.set_it = 1;
		sattr.mode.set_mode3_u.mode = fmode;
		h3_caller_owner(&sattr, hi);
		sattr.size.set_it = 0;
		sattr.atime.set_it = SET_TO_SERVER_TIME;
		sattr.mtime.set_it = SET_TO_SERVER_TIME;

		args.how.createhow3_u.obj_attributes = sattr;
	}
	
	status = hsi_nfs3_call(sb, NFSPROC3_CREATE, &args, &res, &rep);
	if (status)
		goto out;

	if (NFS3_OK != res.status) {
		status = hsi_nfs3_stat_to_errno(res.status);
		goto out_free;
	}

	*new = hsi_nfs3_handle_create(sb,
		res.CREATE3res_u.resok.obj.handle_follows ?
			&res.CREATE3res_u.resok.obj.post_op_fh3_u.handle : NULL,
		res.CREATE3res_u.resok.obj_attributes.attributes_follow ?
			&res.CREATE3res_u.resok.obj_attributes.post_op_attr_u.attributes : NULL);
	if(IS_ERR(*new)){
		status = PTR_ERR(*new);
		*new = NULL;
		goto out_free;
	}

	if (EXCLUSIVE == args.how.mode) {
		struct hsfs_iattr sattr = (*new)->iattr;
		sattr.mode = fmode;
		S_SETMODE(&sattr);
		/* the server keeps the verifier in the time stamps of the new
		 * file (RFC 1813, 3.3.8): set them to now */
		S_SETATIME(&sattr);
		S_SETMTIME(&sattr);
		/* EXCLUSIVE sends no attributes: the owner is set here */
		sattr.uid = hsfs_caller.uid;
		S_SETUID(&sattr);
		if (!(hi->i_mode & S_ISGID)) {
			sattr.gid = hsfs_caller.gid;
			S_SETGID(&sattr);
		}
		status = hsi_nfs_setattr(*new, &sattr);
	}

out_free:
	hsi_nfs3_rep_free(&rep);
out:
	DEBUG_OUT("Out of hsi_nfs3_create, with STATUS = %d", status);
	return status;
	
}

/* ---- from hsi_nfs3_fattr2stat.c ---- */
int hsi_nfs3_fattr2stat(struct fattr3 *attr, struct stat *st)
{
	int err = 0;
	unsigned int type = 0;

	DEBUG_IN("%s", "\n");

	st->st_dev = makedev(0, 0); /* ignored now */
	st->st_ino = (ino_t) (attr->fileid);/*depend on 'use_ino' mount option*/
	type = (unsigned int) (attr->type);
	st->st_mode = (mode_t) (attr->mode & 07777);
	switch (type) {
		case NF3REG :
			st->st_mode |= S_IFREG;
			break;
		case NF3DIR :
			st->st_mode |= S_IFDIR;
			break;
		case NF3BLK :
			st->st_mode |= S_IFBLK;
			break;
		case NF3CHR :
			st->st_mode |= S_IFCHR;
			break;
		case NF3LNK :
			st->st_mode |= S_IFLNK;
			break;
		case NF3SOCK :
			st->st_mode |= S_IFSOCK;
			break;
		case NF3FIFO :
			st->st_mode |= S_IFIFO;
			break;
		default :
		  	err = EINVAL;
			goto out;
	}
	st->st_nlink = (nlink_t) (attr->nlink);
	st->st_uid = (uid_t) (attr->uid);
	st->st_gid = (gid_t) (attr->gid);
	st->st_rdev = makedev(attr->rdev.specdata1, attr->rdev.specdata2);
	st->st_size = (off_t) (attr->size);
	st->st_blksize = 0; /* ignored now */
	st->st_blocks = (blkcnt_t) (attr->used / 512);
	st->st_atime = (time_t) (attr->atime.seconds);
	st->st_mtime = (time_t) (attr->mtime.seconds);
	st->st_ctime = (time_t) (attr->ctime.seconds);

	ST_ATIM_NSEC_SET(st, attr->atime.nseconds);
	ST_MTIM_NSEC_SET(st, attr->mtime.nseconds);
	ST_CTIM_NSEC_SET(st, attr->ctime.nseconds);

 out:
	DEBUG_OUT("with errno %d.\n", err);
	return err;
}

/* ---- from hsi_nfs3_fsinfo.c ---- */
static inline void hsi_fsinfo_to_super(struct hsfs_super *super, 
					FSINFO3resok *fsinfo)
{
	if (super->rsize == 0)
		super->rsize = hsfs_block_size(fsinfo->rtpref, NULL);
	if (super->wsize == 0)
		super->wsize = hsfs_block_size(fsinfo->wtpref, NULL);

	if (fsinfo->rtmax >= 512 && super->rsize > fsinfo->rtmax)
		super->rsize = hsfs_block_size(fsinfo->rtmax, NULL);
	if (fsinfo->wtmax >= 512 && super->wsize > fsinfo->wtmax)
		super->wsize = hsfs_block_size(fsinfo->wtmax, NULL);

	if (super->rsize > HSFS_MAX_FILE_IO_SIZE)
		super->rsize = HSFS_MAX_FILE_IO_SIZE;

	if (super->wsize > HSFS_MAX_FILE_IO_SIZE)
		super->wsize = HSFS_MAX_FILE_IO_SIZE;

	super->dtsize = hsfs_block_size(fsinfo->dtpref, NULL);
	if (super->dtsize > HSFS_PAGE_SIZE * HSFS_MAX_READDIR_PAGES)
		super->dtsize = HSFS_PAGE_SIZE * HSFS_MAX_READDIR_PAGES;

	if (super->dtsize > super->rsize)
		super->dtsize = super->rsize;

	super->rtmax = fsinfo->rtmax;
	super->rtpref = fsinfo->rtpref;
	super->rtmult = fsinfo->rtmult;
	super->wtmax = fsinfo->wtmax;
	super->wtpref = fsinfo->wtpref;
	super->wtmult = hsfs_block_bits(fsinfo->wtmult, NULL);
	super->dtpref = fsinfo->dtpref;
	super->maxfilesize = fsinfo->maxfilesize;
	super->time_delta = fsinfo->time_delta;
	super->properties = fsinfo->properties;
}

int hsi_nfs3_fsinfo(struct hsfs_super *sb, nfs_fh3 *fh, struct nfs_fattr *fattr)
{
	struct h3_rep rep;
	FSINFO3args args;
	FSINFO3res res;
	int ret = 0;

	DEBUG_IN("(%p, %p, %p)", sb, fh, fattr);
       
	memset(&args, 0, sizeof(args));
	args.fsroot = *fh;
	ret = hsi_nfs3_call(sb, NFSPROC3_FSINFO, &args, &res, &rep);

	if (ret)
		goto out;

	if (res.status != 0) {
		ERR("Got error when calling FSINFO: %d.", res.status);
		ret = hsi_nfs3_stat_to_errno(res.status);
		goto fres;
	}

	hsi_fsinfo_to_super(sb, &res.FSINFO3res_u.resok);
	hsi_nfs3_post2fattr(&res.FSINFO3res_u.resok.obj_attributes, fattr);
	if (!(fattr->valid & NFS_ATTR_FATTR))
		ret = hsi_nfs3_do_getattr(sb, fh, fattr, NULL);

fres:
	hsi_nfs3_rep_free(&rep);
out:
	DEBUG_OUT("(%d)", ret);

	return ret;
}

/* ---- from hsi_nfs3_getattr.c ---- */
int hsi_nfs3_do_getattr(struct hsfs_super *sb, struct nfs_fh3 *fh,
			struct nfs_fattr *fattr, struct stat *st)
{
	struct GETATTR3args args;
	struct GETATTR3res res;
	struct h3_rep rep;
	struct fattr3 *attr = NULL;
	int err;
	
	DEBUG_IN("(%p, %p, %p, %p)", sb, fh, fattr, st);

	memset(&args, 0, sizeof(args));
	memset(&res, 0, sizeof(res));
	args.object = *fh;
	err = hsi_nfs3_call(sb, NFSPROC3_GETATTR, &args, &res, &rep);
	if (err)
		goto out_no_free;

	if (NFS3_OK != res.status) {
		err = hsi_nfs3_stat_to_errno(res.status);
		ERR("RPC Server returns failed status : %d.\n", err);
		goto out;
	}
	
	attr = &res.GETATTR3res_u.resok.obj_attributes;
	if (fattr){
		hsi_nfs3_fattr2fattr(attr, fattr);
		DEBUG("get nfs_fattr(V:%x, U:%u, G:%u, S:%llu, I:%llu)",
		      fattr->valid, fattr->uid, fattr->gid, fattr->size, fattr->fileid);
	}
	if (st)
		hsi_nfs3_fattr2stat(attr, st);
	
 out:
	hsi_nfs3_rep_free(&rep);
 out_no_free:
	DEBUG_OUT("with errno %d.\n", err);
	return err;
}

int hsi_nfs3_getattr(struct hsfs_inode *inode, struct stat *st)
{
	int err = 0;
	nfs_fh3 fh;
	struct nfs_fattr fattr;
	
	DEBUG_IN("(%p)", inode);

	hsi_nfs3_getfh3(inode, &fh);
	nfs_init_fattr(&fattr);
	err = hsi_nfs3_do_getattr(inode->sb, &fh, &fattr, st);
	if (err)
		goto out;

	err = nfs_refresh_inode(inode, &fattr);
out:
	DEBUG_OUT("(%d)", err);
	return err;
}

/* ---- from hsi_nfs3_getxattr.c ---- */
/*
 * NFS_ACL (the Solaris side protocol, program 100227) is only there when the
 * libnfs we are built with has a client for it (HAVE_RPC_NFSACL3, libnfs
 * master); otherwise ACLs are not supported.
 */
#ifdef HAVE_RPC_NFSACL3

int hsi_nfs3_getxattr(struct hsfs_inode *inode, u_int mask,
			struct posix_acl **pval , int type)
{
	struct GETACL3args args;
	struct GETACL3res res;
	struct h3_rep rep;
	struct nfsacl_ace *ace;
	unsigned int i, n;
	int err;

	DEBUG_IN("%s","");
	if (!inode->sb->acl_conn)
		return ENOTSUP;

	memset(&args, 0, sizeof(args));
	memset(&res, 0, sizeof(res));
	hsi_nfs3_getfh3(inode, &args.dir);
	args.mask = mask;

	err = hsi_nfs3_acl_call(inode->sb, NFSACL3_GETACL, &args, &res, &rep);
	if (err) {
		ERR("Call acl rpc failed");
		goto out;
	}
	if (NFS3_OK != res.status) {
		ERR("Obtain extern attribute failure : (%d) !", res.status);
		err = hsi_nfs3_stat_to_errno(res.status);
		hsi_nfs3_rep_free(&rep);
		goto out;
	}

	if (type == ACL_TYPE_DEFAULT) {
		ace = res.GETACL3res_u.resok.default_ace.default_ace_val;
		n = res.GETACL3res_u.resok.default_ace.default_ace_len;
	} else {
		ace = res.GETACL3res_u.resok.ace.ace_val;
		n = res.GETACL3res_u.resok.ace.ace_len;
	}

	*pval = posix_acl_alloc(n);
	if (*pval == NULL) {
		err = ENOMEM;
		ERR("Memory allocation failure !");
		hsi_nfs3_rep_free(&rep);
		goto out;
	}
	for (i = 0; i < (*pval)->a_count; i++) {
		(*pval)->a_entries[i].e_tag = ace[i].type & ~0x1000;
		(*pval)->a_entries[i].e_perm = ace[i].perm;
		(*pval)->a_entries[i].e_id = ace[i].id;
	}
	hsi_nfs3_rep_free(&rep);
out:
	DEBUG_OUT("%s","");
	return err;
}

#else /* !HAVE_RPC_NFSACL3 */

int hsi_nfs3_getxattr(struct hsfs_inode *inode, u_int mask,
			struct posix_acl **pval , int type)
{
	(void)inode; (void)mask; (void)pval; (void)type;
	return ENOTSUP;
}

#endif

/* ---- from hsi_nfs3_link.c ---- */
#define MNTNAMLEN 255

int
hsi_nfs3_link(struct hsfs_inode *inode, struct hsfs_inode *newparent,
	      const char *name)
{
	int err=0;
	struct LINK3args args;
	struct LINK3res res;
	struct h3_rep rep;
	struct nfs_fattr fattr;

	DEBUG_IN("Link from (%lu:%lu) to (%lu:%lu)", inode->ino,
		 (unsigned long)inode->private, newparent->ino,
		 (unsigned long)newparent->private);

	memset(&args, 0, sizeof(args));
	memset(&res, 0, sizeof(res));

	if(strlen(name) > NAME_MAX){
		ERR("%s is too long \n",name);
		err=ENAMETOOLONG;
		goto out2;
	}

	hsi_nfs3_getfh3(inode, &args.file);
	hsi_nfs3_getfh3(newparent, &args.link.dir);
	args.link.name=(char *)name;

	err=hsi_nfs3_call(newparent->sb, NFSPROC3_LINK, &args, &res, &rep);
	if(err)
		goto out2;

	if(res.status){
		ERR("Call NFS3 Server Failure (%d) \n", res.status);
		err=hsi_nfs3_stat_to_errno(res.status);
		goto out1;
	}

	nfs_init_fattr(&fattr);
	hsi_nfs3_post2fattr(&res.LINK3res_u.resok.file_attributes, &fattr);

	if (!(fattr.valid & NFS_ATTR_FATTR))
		err = hsi_nfs3_getattr(inode, NULL);
	else
		err = nfs_refresh_inode(inode, &fattr);

out1:
	hsi_nfs3_rep_free(&rep);
out2:
	DEBUG_OUT("  err:%d",err);
	return err;
}

/* ---- from hsi_nfs3_lookup.c ---- */
/*
 * Map file type to S_IFMT bits
 */
static const mode_t nfs_type2fmt[] = {
	[NF3REG] = S_IFREG,
	[NF3DIR] = S_IFDIR,
	[NF3BLK] = S_IFBLK,
	[NF3CHR] = S_IFCHR,
	[NF3LNK] = S_IFLNK,
	[NF3SOCK] = S_IFSOCK,
	[NF3FIFO] = S_IFIFO,
};

void hsi_nfs3_fattr2fattr(struct fattr3 *f, struct nfs_fattr *t)
{
	unsigned int type, minor, major;
	mode_t fmode;
	
	if(f->type > NF3FIFO)
		type = 0;
	else
		type = f->type;
	fmode = nfs_type2fmt[type];
	
	t->mode = (f->mode & ~S_IFMT) | fmode;
	t->nlink = f->nlink;
	t->uid = f->uid;
	t->gid = f->gid;
	t->size = f->size;
	t->du.nfs3.used = f->used;
	
	major = f->rdev.specdata1;
	minor = f->rdev.specdata2;
	t->rdev = makedev(major, minor);
	if ((unsigned)major(t->rdev) != major ||
	    (unsigned)minor(t->rdev) != minor)
		t->rdev = 0;
	
	t->fsid.major = f->fsid;
	t->fsid.minor = 0;
	t->fileid = f->fileid;
	
	hsi_nfs3_time2spec(&(f->atime), &(t->atime));
	hsi_nfs3_time2spec(&(f->mtime), &(t->mtime));
	hsi_nfs3_time2spec(&(f->ctime), &(t->ctime));
	
	t->valid |= NFS_ATTR_FATTR_V3;
}

int hsi_nfs3_post2fattr(struct post_op_attr *p, struct nfs_fattr *t)
{
	if (p->attributes_follow)
		hsi_nfs3_fattr2fattr(&(p->post_op_attr_u.attributes), t);
	
	return p->attributes_follow;
}


int hsi_nfs3_lookup(struct hsfs_inode *parent,struct hsfs_inode **new, 
		    const char *name)
{
	struct hsfs_super *sb = parent->sb;
	struct LOOKUP3args args;
	struct LOOKUP3res res;
	struct h3_rep rep;

	struct nfs_fattr fattr;
	struct nfs_fh name_fh;
	
	int st = 0, err = 0;

	memset(&args, 0, sizeof(args));
	memset(&res, 0, sizeof(res));

	DEBUG_IN("P_I(%p:%llu)", parent, parent->ino);

	if (!strcmp(name, ".")) {
		/* open_by_handle_at(): the kernel asks for "." of an inode it
		 * has no name for, which may be a file; the server cannot
		 * look "." up in a file.  It is the inode itself. */
		struct stat st;

		err = hsi_nfs3_getattr(parent, &st);
		if (!err)
			*new = parent;
		goto out;
	}

	hsi_nfs3_getfh3(parent, &args.what.dir);

	args.what.name = (char *)name;
	err = hsi_nfs3_call(sb, NFSPROC3_LOOKUP, &args, &res, &rep);

	if (err) 
		goto out;

	st = res.status;
	if (NFS3_OK != st){
		ERR("Path (%s) on Server is not "
			"accessible: (%d).",name,st);
		err = hsi_nfs3_stat_to_errno(st);
		hsi_nfs3_rep_free(&rep);
		goto out;
	}

	nfs_init_fattr(&fattr);
	hsi_nfs3_post2fattr(&res.LOOKUP3res_u.resok.obj_attributes, &fattr);
	nfs_copy_fh3(&name_fh, res.LOOKUP3res_u.resok.object.data.data_len,
		     res.LOOKUP3res_u.resok.object.data.data_val);
	
	*new = hsi_nfs_fhget(parent->sb, &name_fh, &fattr);

	hsi_nfs3_rep_free(&rep);
out:
	DEBUG_OUT("with %d, New inode at %p", err, *new);

	return(err);
}

/* ---- from hsi_nfs3_mkdir.c ---- */
struct hsfs_inode *hsi_nfs3_handle_create(struct hsfs_super *sb,
		const nfs_fh3 *nfh, const fattr3 *attr)
{
	struct nfs_fattr fattr;
	struct nfs_fh fh;

	nfs_init_fattr(&fattr);
	if (attr)
		hsi_nfs3_fattr2fattr((struct fattr3 *)attr, &fattr);

	/* Actually, we should do lookup here..... */
	if (!nfh)
		return ERR_PTR(ENOENT);
	
	nfs_copy_fh3(&fh, nfh->data.data_len, nfh->data.data_val);

	return hsi_nfs_fhget(sb, &fh, &fattr);
}

int hsi_nfs3_mkdir (struct hsfs_inode *parent, struct hsfs_inode **new,
	       		const char *name, mode_t mode)
{
	struct hsfs_super *sb = parent->sb;
	int err = 0;
	MKDIR3args argp;
	MKDIR3res clnt_res;
	struct h3_rep rep;
	
	DEBUG_IN(" ino: %lu.\n", parent->ino);
	memset(&argp, 0, sizeof(argp));
	memset(&clnt_res, 0, sizeof(clnt_res));

	hsi_nfs3_getfh3(parent, &argp.where.dir);

	argp.where.name = (char *)name;
	argp.attributes.mode.set_it = 1;
	argp.attributes.mode.set_mode3_u.mode = mode&0xfff;
	h3_caller_owner(&argp.attributes, parent);

	err = hsi_nfs3_call(sb, NFSPROC3_MKDIR, &argp, &clnt_res, &rep);
	if (err) {	/*RPC error*/
		*new = NULL;
		goto out;
	}
	if (0 != clnt_res.status) {	/*RPC is OK, nfs error*/
		*new = NULL;
		err = hsi_nfs3_stat_to_errno(clnt_res.status);
		goto outfree;
	}

	*new = hsi_nfs3_handle_create(sb,
		clnt_res.MKDIR3res_u.resok.obj.handle_follows ?
			&clnt_res.MKDIR3res_u.resok.obj.post_op_fh3_u.handle : NULL,
		clnt_res.MKDIR3res_u.resok.obj_attributes.attributes_follow ?
			&clnt_res.MKDIR3res_u.resok.obj_attributes.post_op_attr_u.attributes : NULL);
	if(IS_ERR(*new)){
		err = PTR_ERR(*new);
		*new = NULL;
	}

outfree:
	hsi_nfs3_rep_free(&rep);
out:
	DEBUG_OUT(" out, errno:%d\n", err);
	return err;
};

/* ---- from hsi_nfs3_mknod.c ---- */
int
hsi_nfs3_mknod(struct hsfs_inode *parent, struct hsfs_inode **new,
               const char *name,mode_t mode, dev_t rdev)
{
	struct hsfs_super *sb = parent->sb;
	int err=0;
	MKNOD3args args;
	MKNOD3res res;
	struct h3_rep rep;

	DEBUG_IN("the parent ino (%lu),the nlookup is (%lu)",
		 parent->ino, (unsigned long)parent->private);

	memset(&args, 0 , sizeof(args));
	memset(&res, 0 , sizeof(res));

	if(strlen(name) > NAME_MAX){
		ERR("%s  is too long \n",name);
		err=ENAMETOOLONG;
		goto out2;
	}
	// get the fh
	hsi_nfs3_getfh3(parent, &args.where.dir);
	args.where.name=(char *)name;

	// determin the type of the file
	switch(mode&S_IFMT){
		case S_IFREG:
			/* MKNOD cannot make a regular file (RFC 1813), CREATE can */
			return hsi_nfs3_create(parent, new, name, mode & ~S_IFMT);
		case S_IFCHR:
			args.what.type=NF3CHR;
			goto sattrs;
		case S_IFBLK:
			args.what.type=NF3BLK;
sattrs:
			/* chr_device and blk_device share their layout */
			args.what.mknoddata3_u.chr_device.dev_attributes.mode.set_it=1;
			args.what.mknoddata3_u.chr_device.spec.specdata1=major(rdev);
			args.what.mknoddata3_u.chr_device.spec.specdata2=minor(rdev);
			args.what.mknoddata3_u.chr_device.dev_attributes.mode.
						set_mode3_u.mode=mode & 0xfff;
			h3_caller_owner(&args.what.mknoddata3_u.chr_device.dev_attributes, parent);

			break;
		case S_IFSOCK:
			args.what.type=NF3SOCK;
			goto pipe_sattrs;
			break;
		case S_IFIFO:
			args.what.type=NF3FIFO;
pipe_sattrs:
			args.what.mknoddata3_u.pipe_attributes.mode.set_it=1;
			args.what.mknoddata3_u.pipe_attributes.mode.
					set_mode3_u.mode=mode & 0xfff;
			h3_caller_owner(&args.what.mknoddata3_u.pipe_attributes, parent);

			break;
		default :
			err = EINVAL;
			goto out2;
	}
	err=hsi_nfs3_call(sb,NFSPROC3_MKNOD,&args,&res,&rep);
	if(err)
		goto out2;

	if(res.status){
		ERR("Call NFS3 Server Failure:(%d).\n",res.status);
		err=hsi_nfs3_stat_to_errno(res.status);
		goto out1;
	}

	*new = hsi_nfs3_handle_create(sb,
		res.MKNOD3res_u.resok.obj.handle_follows ?
			&res.MKNOD3res_u.resok.obj.post_op_fh3_u.handle : NULL,
		res.MKNOD3res_u.resok.obj_attributes.attributes_follow ?
			&res.MKNOD3res_u.resok.obj_attributes.post_op_attr_u.attributes : NULL);
	if(IS_ERR(*new)){
		err = PTR_ERR(*new);
		*new = NULL;
	}
out1:
	hsi_nfs3_rep_free(&rep);
out2:
	DEBUG_OUT(" err: %d",err);
	return err;	
}

/* ---- from hsi_nfs3_mount.c ---- */
#define NFS_MOUNT_TCP		0x0001

/*
 * Check that the name resolves, IPv6 as well as IPv4 (libnfs connects by name).
 * @saddr gets the IPv4 address when there is one.
 */
static int hsi_gethostbyname(const char *hostname, struct sockaddr_in *saddr)
{
	struct addrinfo hints, *res, *ai;
	int rc;

	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	rc = getaddrinfo(hostname, NULL, &hints, &res);
	if (rc) {
		ERR("mount: can't get address for %s: %s.", hostname,
		    gai_strerror(rc));
		return rc == EAI_SYSTEM ? errno : EINVAL;
	}
	memset(saddr, 0, sizeof(*saddr));
	saddr->sin_family = AF_INET;
	for (ai = res; ai; ai = ai->ai_next) {
		if (ai->ai_family == AF_INET) {
			memcpy(&saddr->sin_addr,
			       &((struct sockaddr_in *)ai->ai_addr)->sin_addr,
			       sizeof(saddr->sin_addr));
			break;
		}
	}
	freeaddrinfo(res);
	return 0;
}

static int hsi_nfsmnt_check_compat(const struct pmap *nfs_pmap,
				const struct pmap *mnt_pmap)
{
	if (nfs_pmap->pm_vers) {
		if (nfs_pmap->pm_vers != 3) {
			ERR("%s: NFS version %ld is not supported, only 3.",
					progname, nfs_pmap->pm_vers);
			goto out_bad;
		}
	}

	if (mnt_pmap->pm_vers) {
		if (mnt_pmap->pm_vers != 3)
			ERR("%s: NFS mount version %ld is not supported, only 3.",
				progname, mnt_pmap->pm_vers);
		goto out_bad;
	}

	return 0;
out_bad:
	return 1;
}

static int hsi_nfs3_parse_options(char *old_opts, struct hsfs_super *super,
				  int *retry, clnt_addr_t *mnt_server,
				  clnt_addr_t *nfs_server,
				  char *new_opts, const int opt_size)
{
	struct sockaddr_in *mnt_saddr = &mnt_server->saddr;
	struct pmap *mnt_pmap = &mnt_server->pmap;
	struct pmap *nfs_pmap = &nfs_server->pmap;
	char *opt, *opteq, *p, *opt_b, *tmp_opts;
	int open_quote = 0, len = 0;
	char *mounthost = NULL;
	char cbuf[128];

	len = strlen(new_opts);
	tmp_opts = xstrdup(old_opts);
	for (p=tmp_opts, opt_b=NULL; p && *p; p++) {
		if (!opt_b)
			opt_b = p;		/* begin of the option item */
		if (*p == '"')
			open_quote ^= 1;	/* reverse the status */
		if (open_quote)
			continue;		/* still in a quoted block */
		if (*p == ',')
			*p = '\0';		/* terminate the option item */
		if (*p == '\0' || *(p+1) == '\0') {
			opt = opt_b;		/* opt is useful now */
			opt_b = NULL;
		}
		else
			continue;		/* still somewhere in the option item */

		if (strlen(opt) >= sizeof(cbuf))
			goto bad_parameter;
		if ((opteq = strchr(opt, '=')) && isdigit((int)opteq[1])) {
			int val = atoi(opteq + 1);	
			*opteq = '\0';
			if (!strcmp(opt, "rsize"))
				super->rsize = val;
			else if (!strcmp(opt, "wsize"))
				super->wsize = val;
			else if (!strcmp(opt, "timeo"))
				super->timeo = val;
			else if (!strcmp(opt, "retrans"))
				super->retrans = val;
			else if (!strcmp(opt, "acregmin"))
				super->acregmin = val;
			else if (!strcmp(opt, "acregmax"))
				super->acregmax = val;
			else if (!strcmp(opt, "acdirmin"))
				super->acdirmin = val;
			else if (!strcmp(opt, "acdirmax"))
				super->acdirmax = val;
			else if (!strcmp(opt, "actimeo")) {
				super->acregmin = val;
				super->acregmax = val;
				super->acdirmin = val;
				super->acdirmax = val;
			}
			else if (!strcmp(opt, "retry"))
				*retry = val;
			else if (!strcmp(opt, "port"))
				nfs_pmap->pm_port = val;
			else if (!strcmp(opt, "mountport"))
			        mnt_pmap->pm_port = val;
			else if (!strcmp(opt, "mountprog"))
				mnt_pmap->pm_prog = val;
			else if (!strcmp(opt, "mountvers"))
				mnt_pmap->pm_vers = val;
			else if (!strcmp(opt, "mounthost"))
				mounthost=xstrndup(opteq+1, strcspn(opteq+1," \t\n\r,"));
			else if (!strcmp(opt, "nfsprog"))
				nfs_pmap->pm_prog = val;
			else if (!strcmp(opt, "nfsvers") ||
				 !strcmp(opt, "vers")) {
				nfs_pmap->pm_vers = val;
				opt = "nfsvers";
			} else if (!strcmp(opt, "namlen")) {
				continue;
			} else if (!strcmp(opt, "addr")) {
				/* ignore */;
				continue;
 			} else
				goto bad_parameter;
			sprintf(cbuf, "%s=%s,", opt, opteq+1);
		} else if (opteq) {
			*opteq = '\0';
			if (!strcmp(opt, "proto")) {
				if (!strcmp(opteq+1, "udp")) {
					nfs_pmap->pm_prot = IPPROTO_UDP;
					mnt_pmap->pm_prot = IPPROTO_UDP;
					super->flags &= ~NFS_MOUNT_TCP;
				} else if (!strcmp(opteq+1, "tcp")) {
					nfs_pmap->pm_prot = IPPROTO_TCP;
					mnt_pmap->pm_prot = IPPROTO_TCP;
					super->flags |= NFS_MOUNT_TCP;
				} else
					goto bad_parameter;
			} else if (!strcmp(opt, "sec")) {
				char *secflavor = opteq+1;
				WARNING("Warning: ignoring sec=%s option", secflavor);
					continue;
			} else if (!strcmp(opt, "mounthost"))
				mounthost=xstrndup(opteq+1,
						   strcspn(opteq+1," \t\n\r,"));
			 else if (!strcmp(opt, "context")) {
				WARNING("Warning: ignoring context option");
			 } else
				goto bad_parameter;
			sprintf(cbuf, "%s=%s,", opt, opteq+1);
		} else {
			int val = 1;
			if (!strncmp(opt, "no", 2)) {
				val = 0;
				opt += 2;
			}
			if (!strcmp(opt, "bg"))
				continue;
			else if (!strcmp(opt, "fg"))
				continue;
			else if (!strcmp(opt, "soft")) {
				continue;
			} else if (!strcmp(opt, "hard")) {
				continue;
			} else if (!strcmp(opt, "intr")) {
				continue;
			} else if (!strcmp(opt, "posix")) {
				continue;
			} else if (!strcmp(opt, "cto")) {
				continue;
			} else if (!strcmp(opt, "ac")) {
				continue;
			} else if (!strcmp(opt, "tcp")) {
				if (val) {
					nfs_pmap->pm_prot = IPPROTO_TCP;
					mnt_pmap->pm_prot = IPPROTO_TCP;
					super->flags |= NFS_MOUNT_TCP;
				} else {
					mnt_pmap->pm_prot = IPPROTO_UDP;
					nfs_pmap->pm_prot = IPPROTO_UDP;
				}
			} else if (!strcmp(opt, "udp")) {
				super->flags &= ~NFS_MOUNT_TCP;
				if (!val) {
					nfs_pmap->pm_prot = IPPROTO_TCP;
					mnt_pmap->pm_prot = IPPROTO_TCP;
					super->flags |= NFS_MOUNT_TCP;
				} else {
					nfs_pmap->pm_prot = IPPROTO_UDP;
					mnt_pmap->pm_prot = IPPROTO_UDP;
				}
			} else if (!strcmp(opt, "lock")) {
				continue;
			} else if (!strcmp(opt, "broken_suid")) {
				continue;
			} else if (!strcmp(opt, "acl")) {
				continue;
			} else if (!strcmp(opt, "rdirplus")) {
				continue;
			} else if (!strcmp(opt, "sharecache")) {
				continue;
			} else {
				WARNING("%s: Unsupported nfs mount option:"
						" %s%s", progname,
						val ? "" : "no", opt);
				goto out_bad;
			}
			sprintf(cbuf, val ? "%s," : "no%s,", opt);
		}
		len += strlen(cbuf);
		if (len >= opt_size) {
			ERR("%s: excessively long option argument", progname);
			goto out_bad;
		}
		strcat(new_opts, cbuf);
	}
	/* See if the nfs host = mount host. */
	if (mounthost) {
		if (hsi_gethostbyname(mounthost, mnt_saddr) != 0)
			goto out_bad;
		*mnt_server->hostname = mounthost;
	}
	free(tmp_opts);
	return 0;
 bad_parameter:
	ERR("%s: Bad nfs mount parameter: %s\n", progname, opt);
	return 0;
 out_bad:
	free(tmp_opts);
	return 1;
}

/*
 * Determine the actual block size (and log2 thereof)
 */
unsigned long hsfs_block_bits(unsigned long bsize, unsigned char *nrbitsp)
{
	/* make sure blocksize is a power of two */
	if ((bsize & (bsize - 1)) || nrbitsp) {
		unsigned char	nrbits;

		for (nrbits = 31; nrbits && !(bsize & (1 << nrbits)); nrbits--)
			;
		bsize = 1 << nrbits;
		if (nrbitsp)
			*nrbitsp = nrbits;
	}

	return bsize;
}

/*
 * Compute and set NFS server blocksize
 */
unsigned long hsfs_block_size(unsigned long bsize, unsigned char *nrbitsp)
{
	if (bsize < HSFS_MIN_FILE_IO_SIZE)
		bsize = HSFS_DEF_FILE_IO_SIZE;
	else if (bsize >= HSFS_MAX_FILE_IO_SIZE)
		bsize = HSFS_MAX_FILE_IO_SIZE;

	return hsfs_block_bits(bsize, nrbitsp);
}

void hsi_validate_mount_data(struct hsfs_super *super, clnt_addr_t *ms,
					clnt_addr_t *ns, int *retry)
{
	struct pmap *mp = &ms->pmap;
	struct pmap *np = &ns->pmap;

	if (!super->timeo)
		super->timeo = 600;

	if (!super->retrans)
		super->retrans = 3;

	if (!super->acregmin)
		super->acregmin = 3;
	if (!super->acregmax)
		super->acregmax = 60;
	if (super->acregmin > super->acregmax) {
		super->acregmin = 3;
		super->acregmax = 60;
	}

	if (!super->acdirmin)
		super->acdirmin = 30;
	if (!super->acdirmax)
		super->acdirmax = 60;
	if (super->acdirmin > super->acdirmax) {
		super->acdirmin = 30;
		super->acdirmax = 60;
	}

	super->bsize = hsfs_block_size(super->bsize, &super->bsize_bits);

	/* init mount server */
	memcpy(&ms->saddr, &super->addr, sizeof(struct sockaddr_in));
	mp->pm_prog = MOUNTPROG;
	mp->pm_vers = MOUNTVERS_NFSV3;
	if (!mp->pm_prot)
		mp->pm_prot = IPPROTO_TCP;

	/* init nfs server */
	memcpy(&ns->saddr, &super->addr, sizeof(struct sockaddr_in));
	np->pm_prog = NFS_PROGRAM;
	np->pm_vers = NFS_V3;
	if (!np->pm_prot)
		np->pm_prot = IPPROTO_TCP;

	/* TCP only: the I/O size is what a TCP connection of libtirpc used */
	super->rsize = super->wsize = 64 * 1024;

	/* init retry */
	if (*retry == -1) {
		*retry = 10000;  /* 10000 mins == ~1 week*/
	}
}

struct hsfs_super_ops hsi_nfs_sop = {
	.alloc_inode = nfs_alloc_inode,
	.destroy_inode = nfs_destroy_inode,
	.setattr = hsi_nfs3_setattr
};

static int hsi_fill_super(struct hsfs_super *super, nfs_fh3 *fh)
{
	struct hsfs_inode *root = NULL;
	struct nfs_fattr fattr;
	struct nfs_fh nfh;
	int ret = 0;

	DEBUG_IN("(SB:%p, FH:%p)", super, fh);

	ret = hsfs_init_icache(super);
	if (ret)
		goto out;

	super->sop = &hsi_nfs_sop;
	super->nops = &hsi_nfs3_ops;
	super->curr_id = 0;
	nfs_init_fattr(&fattr);

	ret = hsi_nfs3_fsinfo(super, fh, &fattr);
	if (ret)
		goto out;

	nfs_copy_fh3(&nfh, fh->data.data_len, fh->data.data_val);
	root = hsi_nfs_fhget(super, &nfh, &fattr);

	if (IS_ERR(root)) {
		ret = PTR_ERR(root);
		goto out;
	}

	super->root = root;
	assert(root->ino == 1);
	
	ret = hsi_nfs3_pathconf(super->root);
	if (ret)
		goto out;
out:
	DEBUG_OUT("(%d)", ret);
	return ret;
}

int nfs3_do_mount(struct hsfs_cmdline_opts *hsfs_opts,
				  struct hsfs_super *super)
{
	char *spec = hsfs_opts->spec;
	char *udata = hsfs_opts->udata;
	char hostdir[1024] = {};
	char *hostname, *dirname, *old_opts;
	char new_opts[1024] = {};
	clnt_addr_t mnt_server = {
		.hostname = &hostname
	};
	clnt_addr_t nfs_server = {
		.hostname = &hostname
	};

	struct pmap  *mnt_pmap = &mnt_server.pmap,
		     *nfs_pmap = &nfs_server.pmap;
	struct pmap  save_mnt, save_nfs;

	uint8_t *rootfh = NULL;
	uint32_t rootfhlen = 0;
	int mntstatus = 0;

	int retry = 0, ret = -1;
	time_t timeout, t;

	DEBUG_IN("(%s, %s)", spec, udata);

	if (strlen(spec) >= sizeof(hostdir)) {
		ERR("%s: excessively long host:dir argument.", progname);
		goto fail;
	}

	hostname = hsfs_opts->hostname;
	dirname = hsfs_opts->hostpath;

	if (hsi_gethostbyname(hostname, &super->addr) != 0)
		goto fail;

	/* add IP address to mtab options for use when unmounting */

	old_opts = udata;
	if (!old_opts)
		old_opts = "";

	retry = -1;
	new_opts[0] = 0;
	if (hsi_nfs3_parse_options(old_opts, super, &retry, &mnt_server,
				    &nfs_server, new_opts, sizeof(new_opts)))
		goto fail;

	if (hsi_nfsmnt_check_compat(nfs_pmap, mnt_pmap))
		goto fail;

	/* Set default options, call after hsi_nfs3_parse_options. */
	hsi_validate_mount_data(super, &mnt_server, &nfs_server, &retry);

	if (nfs_pmap->pm_prot == IPPROTO_UDP || mnt_pmap->pm_prot == IPPROTO_UDP) {
		nfs_error("%s: proto=udp is not supported, use tcp.", progname);
		goto fail;
	}

	if (verbose) {
		INFO("rsize = %d, wsize = %d, timeo = %d, retrans = %d",
		       super->rsize, super->wsize, super->timeo, super->retrans);
		INFO("acreg (min, max) = (%d, %d), acdir (min, max) = (%d, %d)",
		       super->acregmin, super->acregmax, super->acdirmin, super->acdirmax);
		INFO("mountprog = %lu, mountvers = %lu, nfsprog = %lu, nfsvers = %lu",
		       mnt_pmap->pm_prog, mnt_pmap->pm_vers,
		       nfs_pmap->pm_prog, nfs_pmap->pm_vers);
		INFO("mountprot = %lu, mountport = %lu, nfsprot = %lu, nfsvport = %lu",
		       mnt_pmap->pm_prot, mnt_pmap->pm_port,
		       nfs_pmap->pm_prot, nfs_pmap->pm_port);
	}

	memcpy(&save_nfs, nfs_pmap, sizeof(save_nfs));
	memcpy(&save_mnt, mnt_pmap, sizeof(save_mnt));

	timeout = time(NULL) + 60 * retry;
	for (;;) {
		int val = 1;

		if (!hsfs_opts->fg) {
			sleep(val);	/* 1, 2, 4, 8, 16, 30, ... */
			val *= 2;
			if (val > 30)
				val = 30;
		}

		ret = hsi_nfs3_mnt(hostname, mnt_pmap->pm_port, super->timeo,
				   dirname, &rootfh, &rootfhlen, &mntstatus);
		if (!ret && !mntstatus) {
			/* success! */
			break;
		}
		if (!ret) {
			ERR("%s: %s:%s failed, reason given by server: %d.",
					progname, hostname, dirname, mntstatus);
			goto fail;
		}

		memcpy(nfs_pmap, &save_nfs, sizeof(*nfs_pmap));
		memcpy(mnt_pmap, &save_mnt, sizeof(*mnt_pmap));

		if (hsfs_opts->fg) {
			if (ret != ETIMEDOUT) {
				ERR("Mount failed: %d.", ret);
				goto fail;
			}

			t = time(NULL);
			if (t >= timeout) {
				ERR("Mount failed: %d, timeout.", ret);
				goto fail;
			}
			ERR("Mount failed%d.", ret);
			continue;
		}

		if (hsfs_opts->fg && retry > 0)
			goto fail;
	}

	/* nfs3 client */
	ret = hsi_nfs3_conn_open(&super->conn, hostname, nfs_pmap->pm_port,
				 NFS_PROGRAM, NFS_V3, super->timeo);
	if (ret) {
		ERR("Connect to the NFSv3 server failed: %d.", ret);
		goto umnt_fail;
	}
	hsi_nfs3_conn_set_retrans(super->conn, super->retrans);
	ret = hsi_nfs3_conn_null(super->conn);
	if (ret) {
		ERR("Ping remote NFSv3 failed: %d.", ret);
		goto umnt_fail;
	}

#ifdef HAVE_RPC_NFSACL3
	/* acl client */
	if (hsi_nfs3_conn_open(&super->acl_conn, hostname, nfs_pmap->pm_port,
			       NFSACL_PROGRAM, NFSACL_V3, super->timeo) ||
	    hsi_nfs3_conn_null(super->acl_conn)) {
		hsi_nfs3_conn_close(super->acl_conn);
		super->acl_conn = NULL;
		INFO("Not supported ACL.");
	} else {
		hsi_nfs3_conn_set_retrans(super->acl_conn, super->retrans);
	}
#else
	INFO("NFS_ACL is disabled: this libnfs has no client for it.");
#endif

	/* root filehandle */
	{
		nfs_fh3 fh3;

		fh3.data.data_len = rootfhlen;
		fh3.data.data_val = (char *)rootfh;
		if (hsi_fill_super(super, &fh3))
			goto umnt_fail;
		free(rootfh);
	}

	DEBUG_OUT("Success. %d", 0);

	return 0;

umnt_fail:
	free(rootfh);
	hsi_nfs3_conn_close(super->acl_conn);
	hsi_nfs3_conn_close(super->conn);
	super->acl_conn = super->conn = NULL;
	hsi_nfs3_umnt(hostname, mnt_pmap->pm_port, super->timeo, dirname);
fail:
	DEBUG_OUT("Failed with %d", ret);
	return ret ? ret : -1;
}

int nfs3_do_unmount(struct hsfs_cmdline_opts *hsfs_opts,
					struct hsfs_super *super)
{
	char hostdir[1024] = {};
	char *hostname, *dirname;

	strcpy(hostdir, hsfs_opts->spec);
	if (!nfs_parse_devname(hostdir, &hostname, &dirname))
		return -1;

	hsi_nfs3_conn_close(super->acl_conn);
	hsi_nfs3_conn_close(super->conn);
	super->acl_conn = super->conn = NULL;

	hsfs_iput(super->root);

	hsi_nfs3_umnt(hostname, 0, super->timeo, dirname);
	return 0;
}

/* ---- from hsi_nfs3_pathconf.c ---- */
int hsi_nfs3_pathconf(struct hsfs_inode *inode)
{
	struct hsfs_super *sb = inode->sb;
	struct h3_rep rep;
	PATHCONF3args args;
	PATHCONF3res res;
	int ret = 0;

	DEBUG_IN("ino: %lu.", inode->ino);

	memset(&args, 0, sizeof(args));

	hsi_nfs3_getfh3(inode, &args.object);
	ret = hsi_nfs3_call(sb, NFSPROC3_PATHCONF, &args, &res, &rep);

	if (ret)
		goto out;

	if (res.status != 0) {
		ERR("Got error when calling PATHCONF: %d.", res.status);
		ret = hsi_nfs3_stat_to_errno(res.status);
		goto fres;
	}

	sb->namlen = res.PATHCONF3res_u.resok.name_max;

	/* We don't need to update inode here */

/* 	pattr = &res.pathconf3res_u.resok.obj_attributes; */
/* 	if (pattr->present) { */
/* /\* 		memcpy(&sb->root->attr, &pattr->post_op_attr_u.attributes, *\/ */
/* /\* 			sizeof(fattr3)); *\/ */
/* 	} */
fres:
	hsi_nfs3_rep_free(&rep);
out:
	DEBUG_OUT("(%d, %d)", ret, sb->namlen);

	return ret;
}

/* ---- from hsi_nfs3_read.c ---- */
/*hsi_nfs3_read.c*/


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

/* ---- from hsi_nfs3_readdir.c ---- */
static void __get_cookie_verf(struct hsfs_inode *inode, cookieverf3 *verf)
{
	memcpy(verf, &(NFS_I(inode)->cookieverf), NFS3_COOKIEVERFSIZE);
}

static void __set_cookie_verf(struct hsfs_inode *inode, cookieverf3 *verf)
{
	memcpy(&(NFS_I(inode)->cookieverf), verf, NFS3_COOKIEVERFSIZE);
}

static int __alloc_copy_name(struct hsfs_readdir_ctx **hrc, filename3 name)
{
	struct hsfs_readdir_ctx *ctx;
	int len, err = 0;

	ctx = malloc(sizeof(struct hsfs_readdir_ctx));
	if (!ctx){
		err = ENOMEM;
		goto out1;
	}
	
	len = strnlen(name, 255);
	ctx->name = malloc(len + 1);
	if (ctx->name == NULL){
		err = ENOMEM;
		goto out2;
	}

	ctx->name[len] = '\0';
	strncpy(ctx->name, name, len);

	ctx->next = NULL;
	ctx->inode = NULL;
	memset(&ctx->stbuf, 0, sizeof(struct stat));

	if (*hrc != NULL)
		(*hrc)->next = ctx;
	*hrc = ctx;
	
	return 0;

out2:
	free(ctx);
out1:
	return err;
}

static void __free_ctx(struct hsfs_readdir_ctx *ctx)
{
	struct hsfs_readdir_ctx *saved;
	struct hsfs_inode *new;

	while (ctx){
		if (ctx->name)
			free(ctx->name);
		new = ctx->inode;
		if (new)
			hsfs_iput(new);
		saved = ctx->next;
		free(ctx);
		ctx = saved;
	}
}

int hsi_nfs3_readdir(struct hsfs_inode *parent, unsigned int count, uint64_t cookie,
		     struct hsfs_readdir_ctx **ctx)
{
	struct hsfs_super *sb = parent->sb;
	struct h3_rep rep;
	READDIR3args args;
	READDIR3res res;
	struct entry3 *entry;
	struct dirlist3 *dlist;
	struct nfs_fattr fattr;
	struct hsfs_readdir_ctx *temp_hrc = NULL;
	int err, ecount = 0;

	DEBUG_IN("(Cookie 0x%llx, Count %d)", cookie, count);
	
	memset(&args, 0, sizeof(args));
	args.cookie = cookie;
	__get_cookie_verf(parent, &args.cookieverf);
	args.count = count;
	hsi_nfs3_getfh3(parent, &args.dir);
	
	err = hsi_nfs3_call(sb, NFSPROC3_READDIR, &args, &res, &rep);
	if (err)
		goto out1;
	
	if (NFS3_OK != res.status) {
		ERR("Call NFS3 Server failure:(%d).\n", res.status);
		err = hsi_nfs3_stat_to_errno(res.status);
		goto out2;
	}

	nfs_init_fattr(&fattr);
	hsi_nfs3_post2fattr(&res.READDIR3res_u.resok.dir_attributes, &fattr);
	err = nfs_refresh_inode(parent, &fattr);
	if (err)
		goto out2;
	__set_cookie_verf(parent, &res.READDIR3res_u.resok.cookieverf);

	dlist = &res.READDIR3res_u.resok.reply;
	entry = dlist->entries;
	*ctx = NULL;

	while(entry) {
		err = __alloc_copy_name(&temp_hrc, entry->name);
		if (err)
			goto out3;
		if (*ctx == NULL)
			*ctx = temp_hrc;
		temp_hrc->stbuf.st_ino = entry->fileid;
		temp_hrc->off = entry->cookie;
		entry = entry->nextentry;
		ecount++;
	}
	/* We ignore dlist->eof here because Fuse don't need it. */
	hsi_nfs3_rep_free(&rep);
	DEBUG_OUT("Success with %d entries", ecount);
	return 0;

out3:
	__free_ctx(*ctx);
	ctx = NULL;
out2:
	hsi_nfs3_rep_free(&rep);
out1:
	DEBUG_OUT("Failed with error %d", err);
	return err;
}

int hsi_nfs3_readdir_plus(struct hsfs_inode *parent, unsigned int count,
			  uint64_t cookie, struct hsfs_readdir_ctx **ctx, 
			  unsigned int maxcount)
{
	struct hsfs_super *sb = parent->sb;
	struct h3_rep rep;
	struct hsfs_readdir_ctx *temp_hrc = NULL; 
	struct dirlistplus3 *dlist;
	struct entryplus3 *entry;
	READDIRPLUS3args args;
	READDIRPLUS3res res;
	int err, ecount = 0;
	struct nfs_fattr fattr;

	DEBUG_IN("P_I(%p), count(%d), cookie(0x%llx)", parent, count, 
		 cookie);

	memset(&args, 0, sizeof(args));
	args.cookie = cookie;
	__get_cookie_verf(parent, &args.cookieverf);
	args.dircount = count;
	hsi_nfs3_getfh3(parent, &args.dir);
		
	args.maxcount = maxcount;
	
	err = hsi_nfs3_call(sb, NFSPROC3_READDIRPLUS, &args, &res, &rep);
	if (err)
		goto out;

	if (NFS3_OK != res.status) {
		ERR("Call NFS3 Server failure:(%d).\n", res.status);
		err = hsi_nfs3_stat_to_errno(res.status);
		goto out2;
	}
	nfs_init_fattr(&fattr);
	hsi_nfs3_post2fattr(&res.READDIRPLUS3res_u.resok.dir_attributes, &fattr);
	err = nfs_refresh_inode(parent, &fattr);
	if (err)
		goto out2;
	__set_cookie_verf(parent, &res.READDIRPLUS3res_u.resok.cookieverf);

	dlist = &res.READDIRPLUS3res_u.resok.reply;
	entry = dlist->entries;
	*ctx = NULL;

	while(entry){
		struct nfs_fh name_fh;
		struct nfs_fattr fattr;
		struct hsfs_inode *new;

		err = __alloc_copy_name(&temp_hrc, entry->name);
		if (err)
			goto out3;
		if(*ctx == NULL)
			*ctx = temp_hrc;
		temp_hrc->off = entry->cookie;
		temp_hrc->stbuf.st_ino = entry->fileid;
		
		nfs_init_fattr(&fattr);
		hsi_nfs3_post2fattr(&entry->name_attributes, &fattr);
		if (entry->name_handle.handle_follows) {
			nfs_copy_fh3(&name_fh,
				     entry->name_handle.post_op_fh3_u.handle.data.data_len,
				     entry->name_handle.post_op_fh3_u.handle.data.data_val);
			new = hsi_nfs_fhget(sb, &name_fh, &fattr);
		} else if (!strcmp(entry->name, ".")) {
			/* knfsd sends no handle for "." and ".." (at least at
			 * the root of an export): "." is the directory itself. */
			new = hsfs_ilookup(sb, parent->ino);
			if (!new)
				new = ERR_PTR(ENOENT);
		} else {
			/* The server did not return a handle: look it up. */
			new = NULL;
			err = hsi_nfs3_lookup(parent, &new, entry->name);
			if (err)
				new = ERR_PTR(err);
			else if (!new)
				new = ERR_PTR(ENOENT);
		}
		if (IS_ERR(new)){
			err = PTR_ERR(new);
			goto out3;
		}
		temp_hrc->inode = new;
		ecount++;
		entry = entry->nextentry;
	}
	/* We ignore dlist->eof here because Fuse don't need it. */
	hsi_nfs3_rep_free(&rep);
	DEBUG_OUT("with %d entries returned.", ecount);
	return 0;
out3:
	__free_ctx(*ctx);
	*ctx = NULL;
out2:
	hsi_nfs3_rep_free(&rep);
out:
	DEBUG_OUT("with error %d.", err);
	return err;
}

/* ---- from hsi_nfs3_readlink.c ---- */
/*
 * hsi_nfs3_readlink
 * xuehaitao
 * 2012.9.6
 */



int hsi_nfs3_readlink(struct hsfs_inode *inode, char **link)
{
	struct READLINK3args args;
	struct READLINK3res res;
	struct h3_rep rep;
	int st = 0, err = 0;
	int len = 0;

	memset(&res, 0, sizeof(res));
	memset(&args, 0, sizeof(args));

	hsi_nfs3_getfh3(inode, &args.symlink);

	DEBUG_IN("%s\n", "hsi_nfs3_readlink");

	err = hsi_nfs3_call(inode->sb, NFSPROC3_READLINK, &args, &res, &rep);

	if(err)
		goto out2;

	st = res.status;
	if(NFS3_OK != st){
		ERR("the proc of readlink is failed %d\n", st);
		err = hsi_nfs3_stat_to_errno(st);
		goto out1;
	}
	len = strlen(res.READLINK3res_u.resok.data);
	*link = (char *)malloc(len+1);
	if((*link) == NULL){
		goto out1;
	}
	strcpy(*link, res.READLINK3res_u.resok.data);
out1:
	hsi_nfs3_rep_free(&rep);
out2:
	DEBUG_OUT("with errno.%d\n", err);
	return err;
}

/* ---- from hsi_nfs3_rename.c ---- */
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

/* ---- from hsi_nfs3_rmdir.c ---- */
int hsi_nfs3_rmdir (struct hsfs_inode *parent, const char *name)
{
	struct hsfs_super *sb = parent->sb;
	int err = 0;
	diropargs3 argp;
	struct RMDIR3res clnt_res;
	struct h3_rep rep;

	DEBUG_IN(" ino:%lu.\n", parent->ino);

	memset (&argp, 0, sizeof(argp));
	memset (&clnt_res, 0, sizeof(clnt_res));
	
	hsi_nfs3_getfh3(parent, &argp.dir);

	argp.name = (char *) name;
		
	err = hsi_nfs3_call(sb, NFSPROC3_RMDIR, &argp, &clnt_res, &rep);
		
	if (0 != err)
		goto out;
	
	err = hsi_nfs3_stat_to_errno(clnt_res.status); 	/*nfs error.*/
	hsi_nfs3_rep_free(&rep);
out:
	DEBUG_OUT(" out, errno is(%d)\n", err);
	return err;
};

/* ---- from hsi_nfs3_setattr.c ---- */
/*
 * The attributes after a change, with those from before it (wcc_data), so
 * that nfs_refresh_inode() can tell our change from one of another client.
 * Returns 0 if the server sent no attributes after the change.
 */
int hsi_nfs3_wcc2fattr(struct wcc_data *wcc, struct nfs_fattr *fattr)
{
	if (wcc->before.attributes_follow) {
		struct wcc_attr *w = &wcc->before.pre_op_attr_u.attributes;

		fattr->pre_size = w->size;
		hsi_nfs3_time2spec(&w->mtime, &fattr->pre_mtime);
		hsi_nfs3_time2spec(&w->ctime, &fattr->pre_ctime);
		fattr->valid |= NFS_ATTR_FATTR_PRESIZE |
				NFS_ATTR_FATTR_PREMTIME |
				NFS_ATTR_FATTR_PRECTIME;
	}
	return hsi_nfs3_post2fattr(&(wcc->after), fattr);
}

int hsi_nfs3_setattr(struct hsfs_inode *inode, struct nfs_fattr *fattr, struct hsfs_iattr *attr)
{
	int err = 0;
	struct SETATTR3args args;
	struct SETATTR3res res;
	struct h3_rep rep;
	
	DEBUG_IN("%s", "\n");

	/* earlier writes must not come back after a size change */
	if (attr->valid & HSFS_ATTR_SIZE) {
		err = nfs3_inode_commit(inode);
		if (err)
			return err;
	}

	memset(&args, 0, sizeof(args));
	
	hsi_nfs3_getfh3(inode, &args.object);

	if (S_ISSETMODE(attr->valid)) {
		args.new_attributes.mode.set_it = TRUE;
		args.new_attributes.mode.set_mode3_u.mode = attr->mode;
	}
	else
		args.new_attributes.mode.set_it = FALSE;	
 
	if (S_ISSETUID(attr->valid)) {
		args.new_attributes.uid.set_it = TRUE;
		args.new_attributes.uid.set_uid3_u.uid = attr->uid;
	}
	else
		args.new_attributes.uid.set_it = FALSE;
	
	if (S_ISSETGID(attr->valid)) {
		args.new_attributes.gid.set_it = TRUE;
		args.new_attributes.gid.set_gid3_u.gid = attr->gid;
	}
	else
		args.new_attributes.gid.set_it = FALSE;

	if (S_ISSETSIZE(attr->valid)) {
		args.new_attributes.size.set_it = TRUE;
		args.new_attributes.size.set_size3_u.size = attr->size;
	}
	else
		args.new_attributes.size.set_it = FALSE;

	/*
	 * hsx_fuse_stat2iattr() sets HSFS_ATTR_xTIME for any time change and
	 * adds HSFS_ATTR_xTIME_SET unless the caller asked for "now".
	 */
	if (attr->valid & HSFS_ATTR_ATIME) {
		if (S_ISSETATIME(attr->valid)) {
			args.new_attributes.atime.set_it = SET_TO_CLIENT_TIME;
			args.new_attributes.atime.set_atime_u.atime.seconds = attr->atime.tv_sec;
			args.new_attributes.atime.set_atime_u.atime.nseconds = attr->atime.tv_nsec;
		} else
			args.new_attributes.atime.set_it = SET_TO_SERVER_TIME;
	} else
		args.new_attributes.atime.set_it = DONT_CHANGE;

	if (attr->valid & HSFS_ATTR_MTIME) {
		if (S_ISSETMTIME(attr->valid)) {
			args.new_attributes.mtime.set_it = SET_TO_CLIENT_TIME;
			args.new_attributes.mtime.set_mtime_u.mtime.seconds = attr->mtime.tv_sec;
			args.new_attributes.mtime.set_mtime_u.mtime.nseconds = attr->mtime.tv_nsec;
		} else
			args.new_attributes.mtime.set_it = SET_TO_SERVER_TIME;
	} else
		args.new_attributes.mtime.set_it = DONT_CHANGE;

	args.guard.check = FALSE;
	memset(&res, 0, sizeof(res));
	err = hsi_nfs3_call(inode->sb, NFSPROC3_SETATTR, &args, &res, &rep);
	if (err) 
		goto out_no_free;

	if (NFS3_OK != res.status) {
		err = hsi_nfs3_stat_to_errno(res.status);
		ERR("RPC Server returns failed status : %d.\n", err);
		goto out;
	}

	nfs_init_fattr(fattr);
	if (!hsi_nfs3_wcc2fattr(&res.SETATTR3res_u.resok.obj_wcc, fattr)){
		err = EAGAIN;
		ERR("Try again to set file attributes.\n");
		goto out;
	}

 out:
	hsi_nfs3_rep_free(&rep);
 out_no_free:
	DEBUG_OUT("with errno : %d.\n", err);
	return err;
}

/* ---- from hsi_nfs3_setxattr.c ---- */
/* See hsi_nfs3_getxattr.c: NFS_ACL needs a libnfs that has the client */
#ifdef HAVE_RPC_NFSACL3

#define NFS_ACL_DEFAULT_FLAG	0x1000

static struct nfsacl_ace *aces_from(const struct posix_acl *acl, int dflt)
{
	struct nfsacl_ace *v = calloc(acl->a_count ? acl->a_count : 1, sizeof(*v));
	unsigned int i;

	if (!v)
		return NULL;
	for (i = 0; i < acl->a_count; i++) {
		v[i].type = acl->a_entries[i].e_tag | (dflt ? NFS_ACL_DEFAULT_FLAG : 0);
		v[i].id = acl->a_entries[i].e_id;
		v[i].perm = acl->a_entries[i].e_perm;
	}
	return v;
}

int hsi_nfs3_setxattr(struct hsfs_inode *inode, const char *value, int type,
			size_t size)
{
	SETACL3args args;
	SETACL3res res;
	struct h3_rep rep;
	struct posix_acl *acl = NULL;
	struct posix_acl *alloc = NULL;
	struct posix_acl *dfacl = NULL;
	struct nfsacl_ace *aces = NULL, *daces = NULL;
	int error = 0;
	int mask = 0;

	DEBUG_IN("in ino: %lu, mask %d\n", inode->ino, mask);

	if (!inode->sb->acl_conn)
		return ENOTSUP;

	if (type == ACL_TYPE_ACCESS)
		mask |= NFS_ACLCNT | NFS_ACL;
	if (S_ISDIR(inode->i_mode))
		mask |= NFS_DFACLCNT | NFS_DFACL;

	memset(&args, 0, sizeof(args));
	memset(&res, 0, sizeof(res));

	acl = posix_acl_from_xattr(value, size);

	hsi_nfs3_getfh3(inode, &args.dir);
	args.mask = NFS_ACL;

	if (S_ISDIR(inode->i_mode)) {
		args.mask |= NFS_DFACL;
		switch (type) {
		case ACL_TYPE_ACCESS:
			if (hsi_nfs3_getxattr(inode, mask, &dfacl, type))
				goto fail;
			alloc = dfacl;
			break;
		case ACL_TYPE_DEFAULT:
			dfacl = acl;
			if (hsi_nfs3_getxattr(inode, mask, &acl, type))
				goto fail;
			alloc = acl;
			break;
		default:
			goto fail;
		}
	} else if (type != ACL_TYPE_ACCESS)
		goto fail;

	if (acl == NULL) {
		alloc = acl = posix_acl_from_mode(inode->i_mode);
		if (!alloc) {
			DEBUG("error in acl from mode\n");
			goto fail;
		}
	}

	aces = aces_from(acl, 0);
	if (!aces) {
		error = ENOMEM;
		goto fail;
	}
	args.ace_count = acl->a_count;
	args.ace.ace_len = acl->a_count;
	args.ace.ace_val = aces;

	if (dfacl) {
		daces = aces_from(dfacl, 1);
		if (!daces) {
			error = ENOMEM;
			goto fail;
		}
		args.default_ace_count = dfacl->a_count;
		args.default_ace.default_ace_len = dfacl->a_count;
		args.default_ace.default_ace_val = daces;
	}

	error = hsi_nfs3_acl_call(inode->sb, NFSACL3_SETACL, &args, &res, &rep);
	if (!error) {
		error = hsi_nfs3_stat_to_errno(res.status);
		hsi_nfs3_rep_free(&rep);
	}
fail:
	free(aces);
	free(daces);
	if (acl == alloc) {
		free(acl);
		return error;
	} else
		free(acl);
	free(alloc);
	DEBUG_OUT("error is %d\n", error);
	return error;
}

#else /* !HAVE_RPC_NFSACL3 */

int hsi_nfs3_setxattr(struct hsfs_inode *inode, const char *value, int type,
			size_t size)
{
	(void)inode; (void)value; (void)type; (void)size;
	return ENOTSUP;
}

#endif

/* ---- from hsi_nfs3_statfs.c ---- */
int hsi_nfs3_statfs (struct hsfs_inode *inode)
{ 
	struct hsfs_super *sb = inode->sb;
	struct h3_rep rep;
	FSSTAT3args args;
	FSSTAT3res res;
	FSSTAT3resok resok;
	int st = 0;

	memset (&args, 0, sizeof(args));
	memset (&resok, 0, sizeof(resok));

	hsi_nfs3_getfh3(inode, &args.fsroot);

	DEBUG_IN("I(%p:%lu)", inode, inode->ino);

	st = hsi_nfs3_call (sb, NFSPROC3_FSSTAT, &args, &res, &rep);
	if (st)	
		goto out;

	st = res.status;
	if (NFS3_OK != st){

		st = hsi_nfs3_stat_to_errno (st);
		ERR ("rpc request failed: %d\n",st);
		hsi_nfs3_rep_free(&rep);
		goto out;
	}
	resok = res.FSSTAT3res_u.resok;
	inode->sb->tbytes = resok.tbytes;
	inode->sb->fbytes = resok.fbytes;
	inode->sb->abytes = resok.abytes;
	inode->sb->tfiles = resok.tfiles;
	inode->sb->ffiles = resok.ffiles;
	inode->sb->afiles = resok.afiles;
	hsi_nfs3_rep_free(&rep);
out:	
	DEBUG_OUT ("(%d)",st);
	return st;

}

/* ---- from hsi_nfs3_symlink.c ---- */
int hsi_nfs3_symlink(struct hsfs_inode *parent, struct hsfs_inode **new,
		     const char *link, const char *name)
{
	struct hsfs_super *sb = parent->sb;
	struct SYMLINK3args args;
	struct SYMLINK3res res;
	struct h3_rep rep;
	int st = 0, err = 0;

	DEBUG_IN("%s\n", "hsi_nfs3_symlink");

	memset(&res, 0, sizeof(res));
	memset(&args, 0, sizeof(args));

	hsi_nfs3_getfh3(parent, &args.where.dir);
	args.where.name = (char *)name;

	args.symlink.symlink_data = (char *)link;
	args.symlink.symlink_attributes.mode.set_it = 1;
	args.symlink.symlink_attributes.mode.set_mode3_u.mode = 0777;
	h3_caller_owner(&args.symlink.symlink_attributes, parent);

	err = hsi_nfs3_call(sb, NFSPROC3_SYMLINK, &args, &res, &rep);
	if(err)
		goto out2;

	st = res.status;
	if(NFS3_OK != st){
		ERR("the proc of symlink failure:%d\n", st);
		err = hsi_nfs3_stat_to_errno(st);
		goto out1;
	}

	*new = hsi_nfs3_handle_create(sb,
		res.SYMLINK3res_u.resok.obj.handle_follows ?
			&res.SYMLINK3res_u.resok.obj.post_op_fh3_u.handle : NULL,
		res.SYMLINK3res_u.resok.obj_attributes.attributes_follow ?
			&res.SYMLINK3res_u.resok.obj_attributes.post_op_attr_u.attributes : NULL);
	if(IS_ERR(*new)){
		err = PTR_ERR(*new);
		*new = NULL;
	}
out1:
	hsi_nfs3_rep_free(&rep);
out2:
	DEBUG_OUT("with errno %d\n", err);
	return err;
}

/* ---- from hsi_nfs3_unlink.c ---- */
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
	   */
	/* still busy after the retries (the server asked to try again later) */
	{ NFS3ERR_JUKEBOX,      EAGAIN         	},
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

/* ---- WRITE, COMMIT ---- */

/* Commit when this much is waiting for a COMMIT: bounds the memory held. */
#define H3_WLOG_MAX (4u << 20)

/*
 * Test hook: NFS_FUSE_TEST_FLIP_VERIFIER=n makes the first n COMMITs look as
 * if the server had restarted, to exercise the resend (see t0029).
 */
static int flip_verifier(uint8_t *verf)
{
	static int left = -1;

	if (left < 0) {
		const char *e = getenv("NFS_FUSE_TEST_FLIP_VERIFIER");

		left = e ? atoi(e) : 0;
	}
	if (left > 0) {
		left--;
		verf[0] ^= 0xff;
		return 1;
	}
	return 0;
}

/* The write log of an inode, made at the first UNSTABLE write. */
static struct nfs_wlog *wlog_get(struct hsfs_inode *inode)
{
	static pthread_mutex_t make = PTHREAD_MUTEX_INITIALIZER;
	struct nfs_inode *nfsi = NFS_I(inode);
	struct nfs_wlog *w;

	pthread_mutex_lock(&make);
	w = nfsi->wlog;
	if (!w) {
		w = calloc(1, sizeof(*w));
		if (w) {
			pthread_mutex_init(&w->lock, NULL);
			w->tail = &w->ext;
			nfsi->wlog = w;
		}
	}
	pthread_mutex_unlock(&make);
	return w;
}

static void wlog_clear(struct nfs_wlog *w)
{
	while (w->ext) {
		struct nfs_wext *e = w->ext;

		w->ext = e->next;
		free(e);
	}
	w->tail = &w->ext;
	w->bytes = 0;
}

/*
 * One WRITE of @len bytes at @off.  The attributes of the reply are taken
 * over (with the wcc data: see nfs_refresh_inode()).  Returns 0 or an errno;
 * *@n is what the server took, *@committed how it stored it (stable_how) and
 * @verf its write verifier.
 */
static int nfs3_write_rpc(struct hsfs_inode *inode, uint64_t off,
			  const char *buf, uint32_t len, int stable,
			  uint32_t *n, int *committed, uint8_t *verf)
{
	struct hsfs_super *sb = inode->sb;
	struct WRITE3args args;
	struct WRITE3res res;
	struct h3_rep rep;
	int err;

	memset(&args, 0, sizeof(args));
	memset(&res, 0, sizeof(res));
	hsi_nfs3_getfh3(inode, &args.file);
	args.offset = off;
	args.count = len;
	args.data.data_len = len;
	args.data.data_val = (char *)buf;
	args.stable = stable;

	err = hsi_nfs3_call(sb, NFSPROC3_WRITE, &args, &res, &rep);
	if (err)
		return err;
	err = hsi_nfs3_stat_to_errno(res.status);
	if (!err) {
		struct WRITE3resok *ok = &res.WRITE3res_u.resok;
		struct nfs_fattr fattr;

		*n = ok->count;
		*committed = ok->committed;
		memcpy(verf, ok->verf, 8);
		/* Our own change: if the attributes from before it are not
		 * those we have, another client wrote too (and the kernel is
		 * told that its cache is out of date). */
		nfs_init_fattr(&fattr);
		hsi_nfs3_wcc2fattr(&ok->file_wcc, &fattr);
		nfs_refresh_inode(inode, &fattr);
	} else {
		ERR("hsi_nfs3_write failure: %d", err);
	}
	hsi_nfs3_rep_free(&rep);
	return err;
}

/* Write @len bytes at @off stable, in wsize pieces. */
static int nfs3_write_stable(struct hsfs_inode *inode, uint64_t off,
			     const char *p, uint32_t len)
{
	while (len) {
		uint32_t piece = len < inode->sb->wsize ?
				 len : (uint32_t)inode->sb->wsize, n = 0;
		uint8_t verf[8];
		int committed, err;

		err = nfs3_write_rpc(inode, off, p, piece, FILE_SYNC, &n,
				     &committed, verf);
		if (err)
			return err;
		if (n == 0)
			return EIO;	/* never loop on a server that takes nothing */
		off += n;
		p += n;
		len -= n;
	}
	return 0;
}

/* Send everything in the log again, stable.  w->lock is held. */
static int wlog_resend(struct hsfs_inode *inode, struct nfs_wlog *w)
{
	struct nfs_wext *e;

	for (e = w->ext; e; e = e->next) {
		int err = nfs3_write_stable(inode, e->off, e->data, e->len);

		if (err)
			return err;
	}
	wlog_clear(w);
	return 0;
}

/* COMMIT what is in the log; if the server's verifier changed, resend it.
 * w->lock is held. */
static int wlog_commit(struct hsfs_inode *inode, struct nfs_wlog *w)
{
	struct COMMIT3args args;
	struct COMMIT3res res;
	struct h3_rep rep;
	uint8_t verf[8];
	int err;

	if (!w->ext)
		return 0;
	memset(&args, 0, sizeof(args));
	memset(&res, 0, sizeof(res));
	hsi_nfs3_getfh3(inode, &args.file);
	/* offset 0, count 0: the whole file */
	err = hsi_nfs3_call(inode->sb, NFSPROC3_COMMIT, &args, &res, &rep);
	if (err)
		return err;
	err = hsi_nfs3_stat_to_errno(res.status);
	if (!err)
		memcpy(verf, res.COMMIT3res_u.resok.verf, 8);
	hsi_nfs3_rep_free(&rep);
	if (err)
		return err;	/* the log stays: the next flush tries again */
	flip_verifier(verf);
	if (!memcmp(verf, w->verf, sizeof(verf))) {
		wlog_clear(w);
		return 0;
	}
	return wlog_resend(inode, w);
}

/* Make the unstable writes of @inode stable: fsync, flush (close), before its
 * size changes (so that a resend cannot bring back data that was cut off). */
static int nfs3_inode_commit(struct hsfs_inode *inode)
{
	struct nfs_wlog *w = NFS_I(inode)->wlog;
	int err;

	if (!w)
		return 0;
	pthread_mutex_lock(&w->lock);
	err = wlog_commit(inode, w);
	pthread_mutex_unlock(&w->lock);
	return err;
}

static int hsi_nfs3_fsync(struct hsfs_inode *inode, uint64_t fh _U_,
			  int datasync _U_)
{
	return nfs3_inode_commit(inode);
}

static int hsi_nfs3_flush(struct hsfs_inode *inode, uint64_t fh _U_)
{
	return nfs3_inode_commit(inode);
}

/*
 * A WRITE goes out UNSTABLE and the data is kept (wlog_*) until fsync, flush
 * (close), a size change or enough data for a COMMIT.  A write that must be
 * synchronous (direct I/O) goes out FILE_SYNC, after the earlier unstable
 * data has been committed: a resend of that data must not come after, and
 * undo, this write.
 */
int hsi_nfs3_write(struct hsfs_rw_info* winfo)
{
	struct hsfs_inode *inode = winfo->inode;
	struct nfs_wlog *w = NULL;
	uint32_t n = 0, len;
	uint8_t verf[8];
	int err, committed = FILE_SYNC;

	DEBUG_IN("offset 0x%x size 0x%x", (unsigned int)winfo->rw_off,
		(unsigned int)winfo->rw_size);
	winfo->ret_count = 0;
	len = winfo->rw_size < inode->sb->wsize ? winfo->rw_size :
	      (uint32_t)inode->sb->wsize;

	if (winfo->stable != HSFS_FILE_SYNC)
		w = wlog_get(inode);
	else
		w = NFS_I(inode)->wlog;
	if (w)
		pthread_mutex_lock(&w->lock);

	if (winfo->stable == HSFS_FILE_SYNC) {
		if (w && (err = wlog_commit(inode, w)))
			goto out;
		err = nfs3_write_rpc(inode, winfo->rw_off, winfo->data.data_val,
				     len, FILE_SYNC, &n, &committed, verf);
	} else {
		err = nfs3_write_rpc(inode, winfo->rw_off, winfo->data.data_val,
				     len, UNSTABLE, &n, &committed, verf);
	}
	if (err)
		goto out;
	if (n == 0) {
		err = EIO;	/* never loop on a server that takes nothing */
		goto out;
	}

	if (w && committed != FILE_SYNC) {
		struct nfs_wext *e;

		/*
		 * An earlier unstable write was made under another verifier:
		 * the server restarted since and may have lost it.  Send those
		 * again, and this write after them (it may overlap).
		 */
		if (w->ext && memcmp(w->verf, verf, sizeof(verf))) {
			err = wlog_resend(inode, w);
			if (!err)
				err = nfs3_write_stable(inode, winfo->rw_off,
							winfo->data.data_val, n);
			if (err)
				goto out;
			goto done;
		}
		e = malloc(sizeof(*e) + n);
		if (!e) {
			err = ENOMEM;
			goto out;
		}
		e->next = NULL;
		e->off = winfo->rw_off;
		e->len = n;
		memcpy(e->data, winfo->data.data_val, n);
		*w->tail = e;
		w->tail = &e->next;
		w->bytes += n;
		memcpy(w->verf, verf, sizeof(verf));
		if (w->bytes >= H3_WLOG_MAX) {
			err = wlog_commit(inode, w);
			if (err)
				goto out;
		}
	}
done:
	winfo->ret_count = n;
out:
	if (w)
		pthread_mutex_unlock(&w->lock);
	DEBUG_OUT("err %d", err);
	return err;
}

/* ---- from hsi_nfs3_ops.c ---- */

const struct hsfs_nfs_ops hsi_nfs3_ops = {
	.name		= "nfs3",
	.getattr	= hsi_nfs3_getattr,
	.lookup		= hsi_nfs3_lookup,
	.readlink	= hsi_nfs3_readlink,
	.access		= hsi_nfs3_access,
	.statfs		= hsi_nfs3_statfs,
	.readdir	= hsi_nfs3_readdir,
	.readdir_plus	= hsi_nfs3_readdir_plus,
	.read		= hsi_nfs3_read,
	.write		= hsi_nfs3_write,
	.fsync		= hsi_nfs3_fsync,
	.flush		= hsi_nfs3_flush,
	/* NFSv3 is stateless: no .open/.release */
	.create		= hsi_nfs3_create,
	.mkdir		= hsi_nfs3_mkdir,
	.mknod		= hsi_nfs3_mknod,
	.symlink	= hsi_nfs3_symlink,
	.link		= hsi_nfs3_link,
	.unlink		= hsi_nfs3_unlink,
	.rmdir		= hsi_nfs3_rmdir,
	.rename		= hsi_nfs3_rename,
	.getxattr	= hsi_nfs3_getxattr,
	.setxattr	= hsi_nfs3_setxattr,
};
