# Licensing of nfs-fuse

nfs-fuse is free software. The code written for the project (the `fuse/`,
`lib/hsfs_*`, `nfs3/hsi_*`, `nfs4/hsi_*` and `nfs_common/` directories and most
headers in `include/`) is distributed under the **GNU General Public License,
version 2 or (at your option) any later version**; the file headers say so.

This file lists what else is in the tree and under which terms, so that
nobody has to find out by reading every header. It describes the state of the
sources, it is not legal advice.

## Third-party and imported code

| Files | Origin | Terms |
|---|---|---|
| `lib/libnfs*.c`, `lib/init.c`, `lib/nfs_v4.c`, `include/libnfs-*.h`, `include/slist.h` | libnfs, Ronnie Sahlberg (see `README.libnfs`) | LGPL-2.1-or-later |
| `nfs/libnfs-raw-nfs.h` | libnfs | BSD 2-clause |
| `nfs4/libnfs-raw-nfs4.h` | libnfs, derived from RFC 3530 | the IETF Trust text of the RFC |
| `nfs3/fstab.c`, `nfs3/nfs_mntent.c`, `include/fstab.h`, `include/nfs_mntent.h`, `include/nfs_paths.h`, `include/mount_constants.h`, `utils/mount/parse_dev.*` | nfs-utils (`README.nfs-utils`) | GPL-2.0-or-later |
| `include/hsfs/list.h`, `bitops.h`, `hash.h`, `hashtable.h`, `log2.h` | Linux kernel | GPL-2.0 (the kernel's licence; see below) |
| `fuse/fuse_misc.h` | libfuse, Miklos Szeredi | LGPL-2.0 |
| `nfs3/mount.x` | Sun RPC | Sun RPC licence (permissive, see the file) |
| `nfs3/acl3.x` | Solaris NFS ACL protocol | CDDL-1.0 (see the file) |
| `contrib/pjdfstest-c`, `contrib/pjdfstest-rust` | git submodules, test suites only | their own licences; never built into or shipped with nfs-fuse |

Files that carry no notice at all (most headers and some of the 2012 sources)
are part of the project and are covered by the licence of the project.

## Things that need a decision

1. **The licence of the whole is not stated in one place.** `LICENSE` is the
   GPLv3 text, `COPYING` is the Linux kernel's GPLv2 text including its note
   about system calls (which does not apply to this project), and the headers say
   "GPL version 2 or later". The headers allow distribution under GPLv3, but the
   headers copied from the kernel are GPL-2.0 only, so a binary that includes
   them can only be distributed under GPLv2. Either replace those headers
   (a hash table and a list are quickly written), or choose GPL-2.0-only for
   the project and make `COPYING` the plain GPLv2 text.
2. **`nfs3/acl3.x` is CDDL.** The CDDL is not compatible with the GPL for
   combined works. The file only describes a wire protocol (the NFS ACL
   protocol), so it should be replaced by a description written from the
   protocol, or the NFSv3 ACL support has to say where it came from.
3. **SPDX tags.** Once 1 is settled, every file should get an
   `SPDX-License-Identifier` line so that tools can check the tree.

## Contributions

Contributions are accepted under the licence of the file they change, with a
`Signed-off-by` line; see `CONTRIBUTING.md`.
