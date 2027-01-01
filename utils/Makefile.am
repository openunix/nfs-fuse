# This is the must have feature that fuse needed.
AM_CPPFLAGS = $(FUSE_CFLAGS) -I$(top_srcdir)/include $(LIBNFS_CFLAGS)
AM_CFLAGS = -Wall -Wextra

noinst_LIBRARIES = libmount.a
libmount_a_SOURCES = mount/parse_dev.c mount/parse_dev.h
