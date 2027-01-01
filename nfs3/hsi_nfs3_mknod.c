/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <errno.h>
#include "hsi_nfs3.h"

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

			break;
		default : break;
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
