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
| `nfs_common/hsi_nfs_inode.c`, `lib/hsfs_inode.c` | adapted from Linux `fs/nfs/inode.c` and `fs/inode.c` | GPL-2.0-only (the kernel's licence; their headers say "or later", which the kernel code does not allow) |
| `contrib/pjdfstest-c`, `contrib/pjdfstest-rust` | git submodules, test suites only | their own licences; never built into or shipped with nfs-fuse |

Files that carry no notice at all (most headers and some of the 2012 sources)
are part of the project and are covered by the licence of the project.

## State of the move to GPLv3

The project is distributed under the GNU General Public License, version 3
or (at your option) any later version (`COPYING`). Most files can go into such
a program as they are: GPL-2.0-or-later and LGPL-2.1-or-later code may be
combined under GPLv3, and BSD-2-Clause is permissive.

Done:

* The headers that were copied from the Linux kernel (`hsfs/list.h`,
  `hash.h`, `hashtable.h`, `log2.h`, `bitops.h`) were replaced by new code
  with the same function and macro names. `bitops.h` was not used and is gone.
* `fuse/fuse_misc.h` (it had been cloned from a private libfuse header) was
  replaced by a short header with the same macros.
* `nfs3/mount.x` and `nfs3/acl3.x` were replaced by descriptions of the MOUNT
  and NFS_ACL protocols written from the wire format; the Sun RPC and CDDL
  texts are no longer in the tree.
* `COPYING` is the GPLv3 text; the kernel's GPLv2 text with its system call
  note was removed.
* Every source file that states its licence has an `SPDX-License-Identifier`.
  The ones with a "version 2 or later" header, and our own files without any
  notice, are `GPL-2.0-or-later`; the rewritten files are `GPL-3.0-or-later`.

Still open, and they stop the program as a whole from being GPLv3:

1. `nfs_common/hsi_nfs_inode.c` (about 1300 lines) is adapted from the Linux
   NFS client's `fs/nfs/inode.c` and `lib/hsfs_inode.c` (about 320 lines) from
   `fs/inode.c`. The kernel is GPL-2.0-only, so these two files are tagged
   `GPL-2.0-only` and have to be rewritten (or kept out of the build) before
   the whole can be GPLv3.
2. `nfs3/fstab.c`, `nfs3/nfs_mntent.c` and a few headers (`fstab.h`,
   `nfs_mntent.h`, `nfs_paths.h`, `mount_constants.h`, `nls.h`) come from
   nfs-utils, util-linux and glibc but lost their headers. They carry no SPDX
   tag until the originals are checked and their notices put back.
3. `nfs4/libnfs-raw-nfs4.h` (from the RFC text) has no SPDX tag.

## Contributions

Contributions are accepted under the licence of the file they change, with a
`Signed-off-by` line; see `CONTRIBUTING.md`.
