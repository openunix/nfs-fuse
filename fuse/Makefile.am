AM_CPPFLAGS = $(FUSE_CFLAGS) -I$(top_srcdir)/include -I$(top_srcdir) $(TIRPC_HEADERS)

AM_CFLAGS = -Wall -Wextra

bin_PROGRAMS = nfs-fuse

# mount(8) runs /sbin/mount.<type> for "mount -t <type>" and fstab entries.
install-exec-hook:
	$(MKDIR_P) $(DESTDIR)$(sbindir)
	$(LN_S) -f $(bindir)/nfs-fuse $(DESTDIR)$(sbindir)/mount.nfs-fuse

uninstall-hook:
	rm -f $(DESTDIR)$(sbindir)/mount.nfs-fuse
# The FUSE layer only reaches the NFSv3 code through the hsfs_nfs_ops table
# and the mount entry points, which are referenced by a library that is
# linked after libhsi_nfs3.a.  Tell the linker they are needed so that their
# archive members are pulled in regardless of the library order.
nfs_fuse_LDFLAGS = -Wl,-u,nfs3_do_mount -Wl,-u,nfs3_do_unmount \
	-Wl,-u,hsi_nfs4_fill_super
nfs_fuse_LDADD = libhsx_fuse.a $(top_builddir)/nfs3/libhsi_nfs3.a \
	$(top_builddir)/nfs4/libhsi_nfs4.a \
	$(top_builddir)/lib/libhsfs.a $(top_builddir)/nfs_common/libhsi_nfsc.a \
	$(top_builddir)/utils/libmount.a $(top_builddir)/lib/libnfsi.a
nfs_fuse_SOURCES = xcommon.c hsfs_main.c hsfs_ops.c

noinst_LIBRARIES = libhsx_fuse.a
libhsx_fuse_a_SOURCES = hsx_fuse_getattr.c hsx_fuse_statfs.c hsx_fuse_init.c \
			hsx_fuse_lookup.c hsx_fuse_fill_reply.c hsx_fuse_mkdir.c \
			hsx_fuse_read.c hsx_fuse_write.c hsx_fuse_open.c hsx_fuse_release.c hsx_fuse_fsync.c hsx_fuse_flush.c \
			hsx_fuse_rmdir.c hsx_fuse_forget.c hsx_fuse_setattr.c \
			hsx_fuse_readlink.c hsx_fuse_symlink.c \
			hsx_fuse_silly.c hsx_fuse_unlink.c hsx_fuse_rename.c hsx_fuse_readdir.c \
			hsx_fuse_opendir.c hsx_fuse_setxattr.c \
			hsx_fuse_mknod.c hsx_fuse_link.c hsx_fuse_create.c \
			hsx_fuse_access.c hsx_fuse_getxattr.c hsx_fuse_stat2iattr.c \
			fuse_misc.h
