AM_CPPFLAGS = $(FUSE_CFLAGS) -I$(top_srcdir)/include -I$(top_srcdir) -I/usr/include/nfsc

AM_CFLAGS = -Wall -Wextra

noinst_LIBRARIES = libhsi_nfs4.a

# hsi_nfs4_rpc.c uses libnfs' XDR types, which clash with libtirpc's: it must
# never include hsfs headers, and hsi_nfs4.c must never include libnfs ones.
libhsi_nfs4_a_CPPFLAGS = $(AM_CPPFLAGS) $(TIRPC_HEADERS)
libhsi_nfs4_a_SOURCES = hsi_nfs4.c hsi_nfs4_rpc.c

noinst_HEADERS = hsi_nfs4_rpc.h
