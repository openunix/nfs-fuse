# nfs-fuse: overall design

nfs-fuse is an NFS client that runs in user space on top of FUSE (libfuse3,
low-level API). It mounts like `mount.nfs` (`nfs-fuse -o ... server:/path dir`)
and supports NFSv3 (with the Solaris NFS_ACL side protocol) and NFSv4.0.

This document describes how the whole program fits together. The NFSv4 parts
have their own, more detailed document, [nfs4-design.md](nfs4-design.md); the
private copy of libnfs is described in [../README.libnfs](../README.libnfs).

Contents

1. [Status](#1-status)
2. [Source layout](#2-source-layout)
3. [Architecture](#3-architecture)
4. [Life of a mount](#4-life-of-a-mount)
5. [Core data structures](#5-core-data-structures)
6. [The FUSE layer](#6-the-fuse-layer)
7. [The protocol layer and its dispatch table](#7-the-protocol-layer-and-its-dispatch-table)
8. [NFSv3](#8-nfsv3)
9. [NFSv4.0](#9-nfsv40)
10. [Identity, permissions and caching](#10-identity-permissions-and-caching)
11. [Concurrency](#11-concurrency)
12. [Errors](#12-errors)
13. [Build and dependencies](#13-build-and-dependencies)
14. [Testing](#14-testing)
15. [Known limitations and roadmap](#15-known-limitations-and-roadmap)
16. [Working conventions](#16-working-conventions)

---

## 1. Status

| Area | NFSv3 | NFSv4.0 |
|---|---|---|
| Lookup, getattr, readdir(plus), readlink, statfs | yes | yes |
| Create, mkdir, mknod, symlink, link, unlink, rmdir, rename | yes | yes |
| Read, write | yes (see limitations) | yes, `UNSTABLE` writes with `COMMIT` |
| setattr (mode, owner, size, times) | yes (`touch -d` is wrong) | yes |
| ACLs | yes (NFS_ACL side protocol) | no |
| Open state, lease, client ID | not needed | yes |
| `UNSTABLE` writes and `COMMIT` | no | yes (milestone W3) |
| Recovery after a server restart | not needed | no (milestone W4) |
| Locking, delegations, Kerberos | no | no |

pjdfstest (the C and the Rust version) pass on an NFSv4 mount apart from one
test that the server's file system cannot do (section 14).

## 2. Source layout

| Directory | What is in it |
|---|---|
| `fuse/` | `hsfs_main.c` (command line, FUSE session, signal handling) and one `hsx_fuse_<op>.c` per FUSE operation. Protocol independent. |
| `lib/` | `hsfs_nfs.c` (mount and unmount, picks the protocol), `hsfs_inode.c` (the inode cache), and the private libnfs copy (`libnfs-sync.c`, `nfs_v4.c`; `libnfs.c`, `init.c` are not built). |
| `nfs_common/` | `hsi_nfs_inode.c`: inode code shared by both protocols (file handle to inode, attribute refresh). |
| `nfs3/` | NFSv3 client: one `hsi_nfs3_<op>.c` per operation, the mount protocol, NFS_ACL (`acl3.x`, `hsi_acl3.c`), fstab parsing. Uses libtirpc. |
| `nfs4/` | NFSv4.0 client: `hsi_nfs4.c` (operations, attribute encoding) and `hsi_nfs4_rpc.c/.h` (COMPOUNDs, client ID, open state, lease). Uses libnfs only as a transport. |
| `include/` | Shared headers. `hsfs.h` (core structures), `hsfs_nfs_ops.h` (dispatch table), `hsx_fuse.h` (FUSE helpers). |
| `utils/mount/` | Device-string parsing taken from nfs-utils (`server:/path`, IPv6, etc.). |
| `man/` | `nfs-fuse.5`, `mount.nfs-fuse.8`. |
| `tests/` | The test suite (section 14). |
| `contrib/` | Third-party test suites as git submodules (pjdfstest, C and Rust). |
| `docs/` | Design documents. |

Names: `hsfs` is the project's original name and is still the prefix of the
core types. `hsx_*` is the FUSE side ("x" for the external interface), `hsi_*`
the protocol side ("i" for implementation).

## 3. Architecture

```
  application: open(), read(), mkdir(), ...
        |
  --------------------------------- kernel ---------------------------------
        |   VFS (dentry/inode/page cache, default_permissions checks)
        |   FUSE kernel module  <--- /dev/fuse --->  libfuse3 (low-level API)
  ------------------------------------------------------------------------
                                              |
                                              v   worker threads, one request each
                              fuse/  hsx_fuse_*.c  FUSE handlers
                                     - decode the request, find the hsfs_inode
                                     - call the protocol through sb->nops
                                     - count lookups, fill the reply
                                              |
                +-----------------------------+----------------------------+
                |                             |                            |
          lib/hsfs_inode.c            include/hsfs_nfs_ops.h         nfs_common/
          inode cache                 struct hsfs_nfs_ops            hsi_nfs_inode.c
          (hash tables, refs)         (per-mount dispatch table)     fh -> inode, attrs
                                              |
                       +----------------------+----------------------+
                       |                                             |
                nfs3/  hsi_nfs3_*.c                          nfs4/  hsi_nfs4.c
                tirpc client calls                           nfs4/  hsi_nfs4_rpc.c
                MOUNT, NFS, NFS_ACL programs                 COMPOUNDs, state, lease
                       |                                             |
                       |                                      libnfs (transport only)
                       +----------------------+----------------------+
                                              |
                                       TCP, ONC RPC, AUTH_SYS
                                              |
                                          NFS server
```

Three ideas shape the design:

* **A thin FUSE layer over a protocol-neutral inode layer.** The `hsx_fuse_*`
  handlers know FUSE but not NFS; the `hsi_*` code knows NFS but not FUSE. They
  meet at `struct hsfs_inode` and `struct hsfs_nfs_ops`.
* **The protocol is chosen per mount** (`sb->nops`), so NFSv3 and NFSv4 live
  side by side and a new version is one more table.
* **The server is the source of truth.** There is no data cache in the client
  (the kernel page cache aside); attributes are cached for the time the mount
  options allow and are refreshed from the attributes that every reply carries.

## 4. Life of a mount

1. **Command line.** `hsfs_main.c` parses the arguments in the `mount.nfs`
   style: `nfs-fuse [-o options] server:/path mountpoint`. FUSE options
   (`allow_other`, `default_permissions`, `max_idle_threads`, ...) are passed on
   to libfuse; NFS options (`nfsvers`/`vers`, `rsize`, `wsize`, `acregmin`,
   `timeo`, `retrans`, ...) fill `struct hsfs_cmdline_opts`. A fake/debug mount
   (`hsfs_ops.c`) exists for tests that must not touch a server.
2. **Mount.** `hsfs_do_mount()` (`lib/hsfs_nfs.c`) picks the protocol from
   `nfsvers`:
   * NFSv3: `nfs3_do_mount()` asks portmap and mountd for the export's file
     handle and creates the NFS and NFS_ACL clients.
   * NFSv4: libnfs connects and sends `PUTROOTFH, LOOKUP...`; the private copy
     returns the root attributes (`nfs_mount2()`), and `hsi_nfs4_fill_super()`
     builds the super block.
   In both cases the result is a `struct hsfs_super` with the dispatch table
   installed and a root inode.
3. **FUSE session.** `fuse_session_new`, mount, daemonize, then
   `fuse_session_loop_mt()`: a pool of worker threads reads requests from
   `/dev/fuse` and runs the handlers.
4. **Unmount.** `fusermount3 -u` (or `umount`) makes the kernel send `DESTROY`;
   the loop returns, the FUSE session is destroyed, and `hsfs_do_unmount()`
   stops the NFSv4 lease renewal and closes the connection. The daemon must
   exit by itself afterwards (tested).

## 5. Core data structures

All in `include/hsfs.h`.

**`struct hsfs_super`** is one mounted file system: the two inode hash tables,
the dispatch table (`nops`), the protocol's private data (`private`: the libnfs
context for NFSv4, tirpc clients for NFSv3), the negotiated `rsize`/`wsize`, and
the timeouts and attribute-cache times from the mount options. The code
assumes **one mount per process**; the NFSv4 state is a process global.

**`struct hsfs_inode`** is a cached object. It holds the attributes
(`hsfs_iattr`: mode, uid, gid, size, times), the link count, the file handle
(in the protocol's own inode structure that embeds it: `struct nfs_inode` with
the `nfs_fh`, plus for NFSv4 the parent handle and name last seen), and two
counters:

* `i_count`: references held inside the program (`hsfs_iget5_locked`/`hsfs_iput`);
* `private`: **the number of lookups the kernel has done** on this inode.

The FUSE inode number *is* `hsfs_inode.ino`, a number the program makes up
(`curr_id`); `hsfs_ilookup()` finds an inode by it, `hsfs_iget5_locked()` by
file handle. Two hash tables (`fh_table`, `id_table`) back this.

The lookup count follows the FUSE contract: **every reply that gives the kernel
an inode (`lookup`, `create`, `mkdir`, `mknod`, `symlink`, `link`, and each
entry of `readdirplus`) adds one**, and `forget(nlookup)` subtracts. When the
count reaches zero the program drops its own reference and the inode can be
freed. Getting this wrong aborts the mount (an assertion in
`hsx_fuse_ref_dec`), which is how `link` once crashed it.

**`struct hsfs_rw_info`** describes one read or write chunk: inode, the FUSE
file handle (`fh`), offset, size, a data buffer, and the result (`ret_count`,
`eof`). The FUSE read/write handlers split a request into `rsize`/`wsize`
chunks and call the protocol once per chunk.

**`struct hsfs_readdir_ctx`** is a linked list of directory entries returned by
one protocol `readdir`; each has the FUSE offset (`off`) that resumes after it.

**`struct hsfs_caller`** (thread local `hsfs_caller`) is the uid and gid of the
request being served. Operations that create objects use it to set the owner
(section 10).

## 6. The FUSE layer

`fuse/hsfs_main.c` registers one handler per FUSE operation in
`struct fuse_lowlevel_ops`: `init`, `lookup`, `forget`, `getattr`, `setattr`,
`readlink`, `mknod`, `mkdir`, `unlink`, `rmdir`, `symlink`, `rename`, `link`,
`open`, `read`, `write`, `release`, `fsync`, `opendir`, `readdir`
(`readdirplus`), `statfs`, `access`, `create`, and the xattr calls (POSIX ACLs
only: `getxattr`, `setxattr`). `flush` and `listxattr` are not implemented.

Rules every handler follows:

* **Reply exactly once.** A second reply uses a request libfuse has already
  freed and corrupts its state (this deadlocked the daemon once, in
  `setxattr`). Error paths set `err` and fall into one place that replies.
* **Count the lookup** when the reply carries an inode (section 5).
* **Record the caller** (`hsx_fuse_set_caller`) in handlers that create objects.
* **Protocol operations return 0 or a positive errno**; the handler passes it to
  `fuse_reply_err`.
* **The handler never calls a protocol directly**; it uses `HSFS_NOP(sb, op, ...)`,
  which yields `ENOSYS` for an operation the protocol leaves out.

Open files use the optional per-open state of the table: if the protocol has
`open`/`release`, the value it returns lives in `fi->fh` and comes back in
`rw->fh`; otherwise (NFSv3) the generic code is used and there is no state.
`create` uses the protocol's `create_open` when it has one (NFSv4 does
`OPEN(CREATE)`), else the older `create` whose flags are packed into the mode.
Readdir offsets handed to the kernel must increase along a listing (kernel 7.0
drops entries otherwise); NFSv4 maps `.` and `..` to 1 and 2 and server cookies
`c` to `c + 2`.

## 7. The protocol layer and its dispatch table

`struct hsfs_nfs_ops` (`include/hsfs_nfs_ops.h`) lists what a protocol provides:

| Group | Operations |
|---|---|
| attributes, names | `getattr`, `lookup`, `readlink`, `access`, `statfs` |
| directories | `readdir`, `readdir_plus` |
| data | `read`, `write`, `fsync` |
| open state (optional) | `open`, `release`, `create_open` |
| namespace changes | `create`, `mkdir`, `mknod`, `symlink`, `link`, `unlink`, `rmdir`, `rename` |
| ACLs | `getxattr`, `setxattr` |

`hsi_nfs3_ops` and `hsi_nfs4_ops` are the two tables; each mount stores one in
`sb->nops`. Adding a protocol version means filling a table and a
`fill_super` function; no FUSE handler changes. `struct hsfs_super_ops` is the
smaller, older hook set for inode allocation and `setattr` that the shared inode
code calls back into.

## 8. NFSv3

`nfs3/`. Straightforward RPC mapping: each operation builds the XDR arguments
(generated from `.x` files at build time), calls through the tirpc `CLIENT`, and
converts the `fattr3` in the reply to the inode. The MOUNT protocol and portmap
are used at mount time; the NFS_ACL program (Solaris extension) carries POSIX
ACLs for `getxattr`/`setxattr`. Retries and timeouts follow `timeo`/`retrans`.

Known gaps (see section 15): the root directory listing, `touch -d`, no `COMMIT`
and no `fsync`/`flush` (writes may be `UNSTABLE` without a later `COMMIT`).

## 9. NFSv4.0

`nfs4/`, described in full in [nfs4-design.md](nfs4-design.md). In short:

* **Transport.** libnfs 5.0.3 only sends COMPOUNDs (`rpc_nfs4_compound_async2`);
  none of its NFSv4 file API is used. libnfs and tirpc headers clash, so
  `hsi_nfs4_rpc.c` includes only libnfs headers and `hsi_nfs4.c` only hsfs
  headers; they talk through a plain C interface (`h4_*`, `struct h4_attr`).
  One lock serializes all COMPOUNDs.
* **Attributes.** The file attributes are encoded and decoded by hand
  (`fattr4`, ascending attribute numbers). Every COMPOUND that changes something
  ends in `GETATTR`, so the cache is refreshed without an extra call.
* **State.** The first `OPEN` runs `SETCLIENTID`/`SETCLIENTID_CONFIRM`. A thread
  sends `RENEW` at half the lease time while files are open. There is one
  open-owner; its sequence id is consumed according to RFC 7530 9.1.7. All opens
  of one file share one stateid record, `CLOSE`d with the last release.
* **Names.** FUSE `open` has no name, but NFSv4 `OPEN` needs one, so inodes
  remember the parent handle and name seen at lookup/readdir/create; `open`
  verifies with `GETFH` and falls back to the anonymous stateid.
* **Writes** are `UNSTABLE`; they are kept until `fsync`, `close` (FUSE `flush`), a
  size change or the last release `COMMIT`s them, and sent again if the server's
  write verifier changed (section W3 of `nfs4-design.md`). **O_TRUNC** is done in `open`.

## 10. Identity, permissions and caching

**Credentials.** Every request to the server is `AUTH_SYS` with the **uid and
gid of the nfs-fuse process** (root if root mounted). There is no per-user
credential on the wire and no Kerberos. Consequences, and how they are handled:

* *Who may access the mount.* Without `allow_other`, only the mounting user can
  use the file system.
* *Permission checks.* The server sees one user, so the kernel must check
  access: mount with **`default_permissions`**. NFSv4 `ACCESS` is not used for
  this.
* *Owner of new objects.* The server would make everything owned by the
  mounting user, so create, mkdir, mknod, symlink and `OPEN(CREATE)` carry the
  caller's uid and gid (`hsfs_caller`) in the new object's attributes.
* *NFSv4 owner strings* are sent as the numeric id; this works with Linux
  `nfsd` when idmapping is off (the default for `AUTH_SYS`).

**Caching.** The kernel page cache caches data. Attributes and directory
entries are reported to the kernel with timeouts taken from `acregmin`
(entries) and `acdirmin` (attributes); the program refreshes an inode's
attributes from every reply that carries them. There is no close-to-open
revalidation, no delegation, and no change-attribute check beyond that.

## 11. Concurrency

`fuse_session_loop_mt` runs handlers in several threads. Current rules:

* the inode hash tables and counts are updated with atomic operations or short
  critical sections in `hsfs_inode.c` (several are still marked `XXX` in the
  source as needing a real lock);
* NFSv4: one global lock (`rpc_lock`) serializes COMPOUNDs. The client-ID and
  sequence-id lock is held across `OPEN`/`CLOSE` so that sequence ids are used in
  order, and takes `rpc_lock` inside it. The locks of the open-file table and of
  the remembered names are short and never held across an RPC;
* NFSv3: the tirpc client handles are used from several threads without extra
  locking beyond what libtirpc provides.

## 12. Errors

Protocol operations return `0` or a **positive errno**. The NFS status codes are
mapped near the code that receives them (`nfsstat3`/`nfsstat4` to errno).
Notable NFSv4 mappings: `NFS4ERR_DELAY`/`GRACE` are retried, then `EAGAIN`;
`OPENMODE` is `EBADF`; `LOCKED` is `EAGAIN`; lost state (`EXPIRED`,
`STALE_CLIENTID`, `BAD_STATEID`, ...) is `EIO` for files opened before the loss.
`ENOSYS` means the protocol lacks the operation.

## 13. Build and dependencies

GNU autotools (`./autogen.sh && ./configure && make`).

| Dependency | Use |
|---|---|
| libfuse3 | the FUSE low-level API |
| libtirpc | ONC RPC for NFSv3 (and `rpcgen` for the `.x` files) |
| libnfs **exactly 5.0.3** | NFSv4 transport. The repo also carries a private copy of some libnfs files with local changes ([README.libnfs](../README.libnfs)); the installed library must be 5.0.3 (5.0.2 crashes). |
| GSSAPI headers | checked at configure time |

CI (`.github/workflows/ubuntu-build.yml`) builds libnfs 5.0.3 from source, starts
`nfs-kernel-server`, and runs `make check` and `make distcheck`.

## 14. Testing

`make check` runs the shell tests in `tests/` (each prints TAP lines; exit 77
means skipped; each is limited to 900 s):

| Test | What it covers |
|---|---|
| `t0010` | command line parsing, dry run |
| `t0011` | fake/debug mount, attribute logging |
| `t0012` | NFSv4 read-only: listing, reading, attributes, errors |
| `t0013` | NFSv4: compare a whole source tree through the mount |
| `t0014` | NFSv4 namespace changes: mkdir, link, rename, setattr, errors |
| `t0015` | NFSv4 files: create, write, open modes, open state seen by `nfsd`, ownership, hard links, daemon exits |
| `t0016`, `t0017` | the C and the Rust **pjdfstest** (see below) |

The NFSv4 tests need root, `/dev/fuse`, `fusermount3`, `exportfs` and a running
NFS server; otherwise they skip. They export a scratch directory of the local
machine to `127.0.0.1` and compare the mount with the export.

**pjdfstest** lives in `contrib/pjdfstest-c` and `contrib/pjdfstest-rust` (git
submodules, not fetched by default). `t0016`/`t0017` skip unless the submodule
is checked out; they take a few minutes. Results (RHEL 9, `nfsd` on XFS): C
8796 of 8798 pass (`symlink/03` needs a 4095 byte symlink target, which XFS
refuses by itself); Rust 383 passed, none failed, 14 skipped (they need a
read-only remount). `contrib/README.md` says how to run them by hand.

Bugs found with these suites so far: lookups not counted for `link` and the
create family, objects created by other users owned by root, `O_TRUNC` ignored,
several opens of one file getting `OLD_STATEID`, and a double reply that hung
the daemon.

## 15. Known limitations and roadmap

* **NFSv4 W4**: recovery after a server restart or lease expiry (today files
  opened before it fail with `EIO`).
* **NFSv3**: root listing bug, `touch -d` (an explicit time is treated as "now"),
  no `COMMIT`, no `fsync`/`flush`.
* **Scalability**: one mount per process; NFSv4 COMPOUNDs go through one lock.
* **Missing features**: file locking (NLM, NFSv4 locks), delegations, NFSv4.1+,
  Kerberos, NFSv4 ACLs, `flush`, `OPEN_DOWNGRADE`, `splice`.
* **Server grace period**: just after a server start, opens return `EAGAIN` until
  its grace period ends.
* Several internal locks are still marked `XXX`.

## 16. Working conventions

* Work happens on a branch and goes to `main` through a pull request; `main` is
  never pushed to directly and `push --force` is avoided.
* Commits are signed and carry a `Co-Authored-By` line when written with Claude.
* A change that fixes a bug comes with a test that fails without the fix.
* Design documents live in `docs/`; the NFSv4 document is kept in step with the
  code section by section ("as built").
