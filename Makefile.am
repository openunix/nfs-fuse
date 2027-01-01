ACLOCAL_AMFLAGS = -I m4

SUBDIRS =
if INTERNAL_LIBNFS
# builds contrib/libnfs first (./configure --with-internal-libnfs)
SUBDIRS += libnfs-internal
endif
SUBDIRS += include nfs3 nfs4 utils nfs_common lib fuse man tests

EXTRA_DIST = README.md README.libnfs README.nfs-utils README.hsfs CONTRIBUTING.md SECURITY.md CODE_OF_CONDUCT.md REUSE.toml LICENSES docs
