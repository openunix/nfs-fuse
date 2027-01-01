# nfs-fuse
NFS client implementation by libfuse3 low-level API.

Design: [docs/design.md](docs/design.md) (overall), [docs/nfs3-design.md](docs/nfs3-design.md) (NFSv3), [docs/nfs4-design.md](docs/nfs4-design.md) (NFSv4).

Licence: GPL, see [docs/licensing.md](docs/licensing.md). Contributing: [CONTRIBUTING.md](CONTRIBUTING.md). Security: [SECURITY.md](SECURITY.md). Code of conduct: [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).

## Building

Needs libfuse 3.10 or later and libnfs 5.0.2 or later (`libnfs-dev`; only its public API is used, see [README.libnfs](README.libnfs)). NFSv3 ACLs need a libnfs that has the NFS_ACL client (8.x or the master branch); with a 5.0.x libnfs they are disabled.

    ./autogen.sh && ./configure && make && make check

To build with the libnfs of the submodule `contrib/libnfs` (libnfs 8.1.0) instead of the system's, linked in statically (needs cmake; gives NFSv3 ACLs even where the distribution's libnfs is 5.0.x):

    git submodule update --init contrib/libnfs
    ./autogen.sh && ./configure --with-internal-libnfs && make

Without the submodule, `--with-internal-libnfs` stops with an error. The default is the system's libnfs.

Version 3 and 4.0 of NFS are supported; see `man/nfs-fuse.5`.
