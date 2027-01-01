AM_CPPFLAGS = $(FUSE_CFLAGS) -I$(top_srcdir)/include -I$(top_srcdir) $(LIBNFS_CFLAGS)

AM_CFLAGS = -Wall -Wextra

noinst_LIBRARIES = libhsi_nfs3.a

libhsi_nfs3_a_SOURCES = hsfs_nfs3.c hsfs_nfs3_rpc.c \
			fstab.c nfs_mntent.c hsi_acl3.c
