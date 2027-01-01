AM_CPPFLAGS = $(FUSE_CFLAGS) -I$(top_srcdir)/include -I$(top_srcdir) $(LIBNFS_CFLAGS)

AM_CFLAGS = -Wall -Wextra

noinst_LIBRARIES = libhsi_nfs3.a

libhsi_nfs3_a_SOURCES = hsi_nfs3_rpc.c \
			fstab.c nfs_mntent.c hsi_nfs3_mount.c \
			hsi_nfs3_fattr2stat.c hsi_nfs3_unlink.c hsi_nfs3_getattr.c \
			hsi_nfs3_fsinfo.c hsi_nfs3_pathconf.c hsi_nfs3_statfs.c\
			hsi_nfs3_lookup.c hsi_nfs3_mkdir.c hsi_nfs3_read.c \
			hsi_nfs3_write.c hsi_nfs3_setattr.c \
			hsi_nfs3_rmdir.c hsi_nfs3_readlink.c hsi_nfs3_symlink.c \
			hsi_nfs3_rename.c hsi_nfs3_readdir.c \
			hsi_nfs3_mknod.c  hsi_nfs3_link.c hsi_nfs3_create.c \
			hsi_nfs3_access.c hsi_nfs3_getxattr.c hsi_acl3.c \
			hsi_nfs3_setxattr.c hsi_nfs3_ops.c
