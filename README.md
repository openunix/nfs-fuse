# nfs-fuse
NFS client implementation by libfuse3 low-level API.

Design: [docs/design.md](docs/design.md) (overall), [docs/nfs4-design.md](docs/nfs4-design.md) (NFSv4).

Licence: GPL, see [docs/licensing.md](docs/licensing.md). Contributing: [CONTRIBUTING.md](CONTRIBUTING.md). Security: [SECURITY.md](SECURITY.md). Code of conduct: [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).

## Building

Needs libfuse3, libtirpc, libnfs 5.0.2 or later (`libnfs-dev`; only its public API is used, see [README.libnfs](README.libnfs)) and the GSSAPI headers.

    ./autogen.sh && ./configure && make && make check

Version 3 and 4.0 of NFS are supported; see `man/nfs-fuse.5`.
