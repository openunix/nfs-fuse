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
| `contrib/pjdfstest-c`, `contrib/pjdfstest-rust`, `contrib/xfstests` | git submodules, test suites only | their own licences; never built into or shipped with nfs-fuse |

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

* `nfs_common/hsi_nfs_inode.c`, `lib/hsfs_inode.c` and `include/hsfs/err.h`
  had been adapted from the Linux kernel (`fs/nfs/inode.c`, `fs/inode.c`,
  `include/linux/err.h`). Almost all of the kernel code in them was disabled
  (`#if 0`); they were rewritten to contain only what the program uses,
  with the same function names, and the dead code was dropped. As a side
  effect `IS_ERR()` now really detects error pointers (it never did).

Kept as they are:

1. `nfs3/fstab.c`, `nfs3/nfs_mntent.c` and a few headers (`fstab.h`,
   `nfs_mntent.h`, `nfs_paths.h`, `mount_constants.h`, `nls.h`) come from
   nfs-utils (the mount code moved there from util-linux, `nfs_mntent.c` is
   a private copy of the libc mntent routines) and are kept as upstream has
   them. They have no notice in nfs-utils 2.7.1 either, so they carry none
   here. `REUSE.toml` records them as GPL-2.0-or-later: util-linux says code
   without a notice is GPL-2.0-or-later (`README.licensing`), and nfs-utils
   has 50 files that say "or later" and none that say "version 2 only". That
   can be combined with the GPLv3 of the whole. (Checked against nfs-utils
   2.7.1 and util-linux 2.39. `nfs_paths.h` and `nls.h` are identical to
   nfs-utils 2.7.1; the others are older versions of the upstream files.)
2. `nfs4/libnfs-raw-nfs4.h` (rpcgen output of the RFC 3530 definitions) is
   identical to the file in libnfs 5.0.3, keeps its Internet Society notice,
   and is recorded as BSD-2-Clause: libnfs says its generated
   `libnfs-raw-<protocol>.[ch]` files are under the simplified BSD licence.

3. `nfs3/nfs3.x` (the XDR description of NFSv3) is the `nfs3_prot.x` of the
   SFS sources ("$Id: nfs3_prot.x,v 1.17 2002/10/11 kaminsky"), a
   transcription of RFC 1813. Neither copy has a licence notice (the sibling
   `sfs_prot.x` of SFS says it is public domain, this one says nothing).
   `REUSE.toml` records it under the project's licence. Open question: a new
   transcription from RFC 1813, as was done for `mount.x` and `acl3.x`, would
   make the origin clean.

## Machine-readable licensing

The licence texts are in `LICENSES/` (GPL-3.0-or-later, GPL-2.0-or-later,
LGPL-2.1-or-later, BSD-2-Clause), one per SPDX identifier used in the tree, and
`REUSE.toml` adds the project's copyright to the files that carry none, as the
REUSE specification (https://reuse.software) asks. The eight files kept unchanged from upstream (see above) are covered there
too, so the files themselves stay as upstream has them.

## Contributions

Contributions are accepted under the licence of the file they change, with a
`Signed-off-by` line; see `CONTRIBUTING.md`.
