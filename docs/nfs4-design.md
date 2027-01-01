# NFSv4.0 in nfs-fuse: design

This document describes the NFSv4.0 client of nfs-fuse as it is built. The
program as a whole is described in [design.md](design.md), the NFSv3 client in
[nfs3-design.md](nfs3-design.md), and the way libnfs is used in
[../README.libnfs](../README.libnfs).

Contents

1. [Goals and non-goals](#1-goals-and-non-goals)
2. [libnfs as a transport only](#2-libnfs-as-a-transport-only)
3. [Architecture and dispatch](#3-architecture-and-dispatch)
4. [Transport](#4-transport-hsi_nfs4_rpcc)
5. [Attributes](#5-attributes)
6. [Operations](#6-operations)
7. [Mount](#7-mount)
8. [State model](#8-state-model)
9. [Recovery after a server restart](#9-recovery-after-a-server-restart-or-lease-expiry)
10. [Files removed while open, and the OPEN/CLOSE race](#10-files-removed-while-open-and-the-openclose-race)
11. [Errors](#11-errors)
12. [Concurrency](#12-concurrency)
13. [Design decisions](#13-design-decisions)
14. [Testing](#14-testing)
15. [Known limitations](#15-known-limitations)

---

## 1. Goals and non-goals

Goals

* Every operation the FUSE layer routes (lookup, getattr, setattr, readdir,
  readdirplus, readlink, access, statfs, open, create, read, write, fsync,
  flush, release, mkdir, mknod, symlink, link, unlink, rmdir, rename) works over
  NFSv4.0 against Linux `nfsd`, with the same POSIX behaviour as the NFSv3
  client.
* Real NFSv4 open state (client ID, lease, open-owner, stateids), so that the
  server sees open files and the client can recover them.
* Writes that do not wait for the server's disk (`UNSTABLE` plus `COMMIT`) and
  that survive a server restart.
* Open files keep working across a server restart or an expired lease.
* Build against the public API of an installed libnfs, 5.0.2 or later.

Non-goals

* NFSv4.1 and later (sessions, `CLAIM_FH`, pNFS).
* Byte-range locks, delegations (no callback channel), `OPEN_DOWNGRADE`,
  NFSv4 ACLs and xattrs, Kerberos.
* More than one RPC in flight, or more than one mount per process.

## 2. libnfs as a transport only

libnfs has an NFSv4 client of its own, but every operation there takes a
**path** and walks it from the root again. FUSE's low-level API works on
**inodes**: `lookup(parent_ino, name)`, `readdir(dir_ino, cookie)`,
`getattr(ino)`. There is no "(parent handle, name)" call, so a file system on
top of libnfs' API would need a path per inode, which breaks on rename and hard
links and costs a path walk per operation.

So libnfs is used for the connection, the RPC event loop and the XDR types of
the COMPOUND, and nothing else. The operations are built here as COMPOUNDs on
file handles (`PUTFH` + operation).

* **Public API only.** Nothing of libnfs is copied into the tree and none of
  its private structures is used. The headers are `<nfsc/libnfs.h>`,
  `<nfsc/libnfs-raw.h>` and `<nfsc/libnfs-raw-nfs4.h>`; `configure` takes the
  flags from `pkg-config libnfs` and wants 5.0.2 or later. The XDR types are
  compiled into nfs-fuse, so it must be built against the libnfs it runs with
  (the ABI is not stable).
* **Supported versions.** libnfs 5.0.2 (the one of the distributions) and the
  current master branch (8.x) are built and tested in CI.
* **The `queue_compound()` shim.** libnfs master replaced
  `rpc_nfs4_compound_async2()` with `rpc_nfs4_compound_task2()`, and wants a
  COMPOUND that ends in `READ` or `WRITE` sent with `rpc_nfs4_read_task()` /
  `rpc_nfs4_write_task()` (the data of a `READ` is received into the caller's
  buffer). `queue_compound()` in `hsi_nfs4_rpc.c` hides the difference
  (`HAVE_RPC_NFS4_COMPOUND_TASK2`). Because of it, on master the
  `GETATTR` after a `WRITE` goes in a COMPOUND of its own (its failure is
  ignored: the data is written already). The connection is made with
  `rpc_connect_port_async()` on master, so that libnfs knows it speaks NFSv4.
* **README.libnfs** lists exactly which libnfs functions are used and where.

## 3. Architecture and dispatch

```
 FUSE kernel
     |
 fuse/hsx_fuse_*.c          protocol independent FUSE handlers
     |   HSFS_NOP(sb, op, ...)
 sb->nops  (struct hsfs_nfs_ops)          chosen at mount time
     |                          \
 nfs3/hsfs_nfs3.c          nfs4/hsi_nfs4.c       attribute encoding/decoding,
 nfs3/hsfs_nfs3_rpc.c           |                open files, glue to the inode
                           nfs4/hsi_nfs4_rpc.c   COMPOUND building/parsing,
                                |                client ID, state, event loop
                              libnfs (-lnfs)
```

Shared by both protocols: the inode layer (`nfs_common/hsi_nfs_inode.c`,
`lib/hsfs_inode.c`), keyed by file handle and `fileid`. `NFS_MAXFHSIZE` is 128
in both protocols.

**The dispatch table.** `struct hsfs_nfs_ops` (`include/hsfs_nfs_ops.h`) has one
function pointer per operation the FUSE layer needs. `HSFS_NOP(sb, op, ...)`
calls it, or yields `ENOSYS` if the protocol leaves it `NULL`. `sb->nops` is
set by `hsi_nfs4_fill_super()` (`hsi_nfs4_ops`). The NFSv4 table fills in every
operation except `create` (the optional `create_open` is used instead, see
section 6) and `getxattr`/`setxattr`, which are the NFSv3-only POSIX ACL
operations. The optional `open`, `release`, `create_open`, `fsync` and `flush`
entries exist for protocols with open state: when they are `NULL`, as for
NFSv3, the FUSE layer uses a dummy `fi->fh`. The `fi->fh` of an NFSv4 open
points to a `struct h4_file` and reaches `read`/`write` through
`hsfs_rw_info.fh`.

**Two translation units.** `hsi_nfs4_rpc.c` includes only libnfs headers and
exposes a plain C interface (`nfs4/hsi_nfs4_rpc.h`: `h4_*` functions, raw
attribute bytes, file handles, strings). `hsi_nfs4.c` includes only hsfs
headers. The split keeps libnfs' XDR types out of the hsfs headers (it was
needed when the NFSv3 client used libtirpc, whose types clash with libnfs');
it also gives a clean interface, and it is kept. Nothing enforces it but the
comment in `nfs4/Makefile.am`. Because the FUSE objects do not reference the
NFSv3 code directly, `fuse/Makefile.am` forces the mount entry points into the
link with `-Wl,-u,...`.

## 4. Transport (`hsi_nfs4_rpc.c`)

* **One lock, one call at a time.** A mutex (`rpc_lock`) serializes calls:
  there is one connection and libnfs' event loop is not thread safe while FUSE
  runs multi-threaded. The lock is a static, so **one mount per process**.
* **A call** is `queue_compound()`, then `poll()` (100 ms steps) and
  `rpc_service()` until the callback fires, 60 s overall.
* **The reply** is only valid inside the callback, so a per-operation handler
  copies what it needs there (attribute bytes, file handle, link text, the
  `READ` data on libnfs 5.0.x).
* **Timeouts.** On timeout the call is abandoned: its record is heap allocated
  and flagged, and if the reply arrives later the callback frees it without
  touching the caller's (gone) data.
* **Request buffer.** libnfs sizes the request buffer from an `alloc_hint`;
  the payload of a `WRITE` has to be counted in, or writes over about 3.5 KB
  fail to encode.
* **`DELAY` and `GRACE`.** `NFS4ERR_DELAY` is retried 30 times, 200 ms apart.
  `NFS4ERR_GRACE` is retried for up to 150 s (a restarted server refuses
  ordinary requests until its grace period, about a lease time, is over). The
  lock is released while sleeping, so other requests, reclaims among them, go
  through. A request that carries a stateid from an `OPEN` is the exception: a
  server in its grace period answers `GRACE` to a stateid from before its
  restart, so the request is not waited for but reported as "state lost"
  (section 9).
* **Reconnect and resend.** When the connection is dead (`rpc_service()` fails,
  or libnfs fails the request because the connection is gone) the transport
  disconnects and connects again to the mount's server (up to 60 s; the server
  may need a moment to listen) and sends the request again, at most 3 times.
  Only requests that are safe to resend are resent. A request that carries an
  open-owner sequence id (`OPEN`, `OPEN_CONFIRM`, `CLOSE`) is not: it fails with
  an unknown outcome and the open-owner is replaced (section 8). `lib/hsfs_nfs.c`
  also sets libnfs' autoreconnect.
* **Sequence-id calls do not retry inside the transport** (`compound_ex()` has
  a no-retry mode): every attempt uses a sequence id, so the caller rebuilds
  the request for each attempt and does its own `DELAY`/`GRACE` waiting.
* **Errors** are mapped from `nfsstat4` to errno in one table (section 11).
* **"State lost" flag.** A per-thread flag records that the last COMPOUND
  failed with `STALE_CLIENTID`, `EXPIRED`, `STALE_STATEID`, `BAD_STATEID` or
  `OLD_STATEID` (`h4_state_lost()`, `h4_state_old()`), for the recovery in
  `hsi_nfs4.c`.

## 5. Attributes

Requested sets (bitmaps over the attribute numbers of RFC 7530):

| Use | Attributes |
|---|---|
| getattr, lookup, and every reply that refreshes an inode | type, change, size, fsid, fileid, mode, numlinks, owner, owner_group, rawdev, space_used, time_access, time_metadata, time_modify |
| readdir | type, fileid |
| readdirplus | the getattr set + `filehandle` |
| statfs | files_avail/free/total, maxname, space_avail/free/total |

**Decoding.** The decoder walks the returned bitmap in ascending order and
fails with `EIO` on an attribute it did not ask for. It fills `struct
nfs_fattr`, setting a `valid` bit per attribute, because `hsi_nfs_fhget()` and
`nfs_update_inode()` key off those bits. `mode` combines the permission bits
with the `S_IFMT` type from `type`.

**Owner and group** arrive as strings: a number, `uid@domain` or
`name@domain`. Numbers are used as they are; names go through
`getpwnam_r`/`getgrnam_r` with the domain stripped; unknown names become 65534.
In the other direction (`SETATTR`, `CREATE`, `OPEN(CREATE)`) the numeric id is
sent as a string (`"1234"`). Linux `nfsd` accepts that when idmapping is off,
which is the default for `AUTH_SYS`; with idmapping on, `chown` fails with
`NFS4ERR_BADOWNER`, mapped to `EINVAL`. Sending `name@domain` is not done.

**Encoding** (`encode_sattr()`) writes the values in ascending attribute number:
size, mode, owner, owner_group, time_access_set, time_modify_set. An explicit
time is sent as a client time; `UTIME_NOW` as "server time". The FUSE glue marks
an explicit time with both `HSFS_ATTR_ATIME` and `HSFS_ATTR_ATIME_SET` and "now"
with the first only.

**Owner of new objects.** All requests are sent with the uid and gid of the
nfs-fuse process (`AUTH_SYS`), so the server would make every new object
belong to the mounting user. `create`, `mkdir`, `mknod`, `symlink` and
`OPEN(CREATE)` therefore carry the uid and gid of the calling process
(`hsfs_caller`) in the attributes of the new object; in a directory with the
setgid bit the group is left to the server.

There is no attribute cache of our own: every `getattr` goes to the server
(the kernel caches using `acregmin`/`acdirmin`), and every reply that carries
attributes refreshes the inode.

## 6. Operations

| Operation | COMPOUND | Notes |
|---|---|---|
| getattr | `PUTFH, GETATTR` | refreshes the inode, then `hsfs_generic_fillattr()` |
| lookup | `PUTFH, LOOKUP, GETFH, GETATTR` | `.` omits `LOOKUP`, `..` uses `LOOKUPP`; the result goes through `hsi_nfs_fhget()`; the parent handle and name are remembered (section 8) |
| readdir | `PUTFH, READDIR` | entries carry `d_type` from the type attribute |
| readdirplus | `PUTFH, READDIR` + `filehandle` attr | no `LOOKUP` per entry; falls back to `LOOKUP` if the server omits the handle |
| readlink | `PUTFH, READLINK` | |
| access | `PUTFH, ACCESS` | `ACCESS4_*` and `ACCESS3_*` have identical values, so FUSE's mask is passed through; `EACCES` if a supported, requested bit is not granted |
| statfs | `PUTFH, GETATTR` | fills the `sb` fields; `namlen` is replaced by the server's `maxname` |
| read | `PUTFH, READ` | the open stateid, or the anonymous one; at most `rsize` per call |
| write | `PUTFH, WRITE, GETATTR` | at most `wsize` per call; `UNSTABLE` (section 8) |
| open | `PUTFH dir, OPEN(name, NOCREATE), GETFH, GETATTR` (+ `OPEN_CONFIRM`) | by the remembered name, verified (section 8) |
| create (`create_open`) | `PUTFH dir, OPEN(name, CREATE), GETFH, GETATTR, PUTFH dir, GETATTR` (+ `OPEN_CONFIRM`) | `GUARDED` for `O_EXCL`, else `UNCHECKED` (size 0 for `O_TRUNC`), with mode and owner |
| release | `PUTFH, CLOSE` | only for the last open of the file |
| mkdir, symlink, mknod (fifo, socket, devices) | `PUTFH dir, CREATE, GETFH, GETATTR(new), PUTFH dir, GETATTR(dir)` | `mknod` of a regular file is `OPEN(CREATE)` followed by a `CLOSE` |
| unlink, rmdir | `PUTFH dir, LOOKUP, GETFH, GETATTR` for the type, then `PUTFH dir, REMOVE, GETATTR(dir)` | see below |
| rename | `PUTFH src, SAVEFH, PUTFH dst, RENAME, GETATTR(dst), RESTOREFH, GETATTR(src)` | |
| link | `PUTFH file, SAVEFH, PUTFH dir, LINK, GETATTR(dir), PUTFH file, GETATTR(file)` | |
| setattr | `PUTFH, SETATTR, GETATTR` | anonymous stateid; the truncation of an `O_TRUNC` open uses the open stateid |
| fsync, flush | `PUTFH, COMMIT` | section 8 |

Every mutating COMPOUND also returns the attributes it changed (the object and
the directories), so the inode cache needs no extra call. A failure to refresh
is ignored: it only costs a later `GETATTR`.

`unlink` and `rmdir` cost two round trips because `REMOVE` removes anything and
a COMPOUND cannot branch; the type is needed to return `EISDIR` / `ENOTDIR`.
The two steps are not atomic (the same race as NFSv3).

**Readdir.**

* *Sizing.* `dircount` is the FUSE buffer size, `maxcount` is 2x (4x for plus),
  each clamped (1 KiB to 1 MiB, with a floor of 8 KiB / 32 KiB for `maxcount`).
* *Cookie verifier.* It is kept in `nfs_inode->cookieverf` of the directory and
  sent only for non-zero cookies. Two concurrent listings of one directory share
  it, which is harmless unless the directory changes between them (`ESTALE`).
* *`.` and `..`.* A v4 server never lists them; POSIX readdir expects them.
  They are added at the start of a listing, and every offset given to the
  kernel increases along the listing (newer kernels drop entries otherwise):
  `.` is offset 1, `..` is 2, and a server cookie `c` is offset `c + 2`. A
  listing resumed at 0, 1 or 2 starts the server's listing from its cookie 0
  (after `.`/`..` as needed). In `readdirplus` they carry the directory's own
  inode (the kernel ignores their attributes).

**`O_TRUNC`.** libfuse tells the kernel that the file system truncates
atomically, so `open` receives `O_TRUNC` and must truncate itself: a `SETATTR`
of size 0 with the new stateid, after the file's unstable writes were
committed (so that a resend cannot bring truncated data back).

**Device numbers** of character and block devices (`rawdev`) are copied into
the inode by `nfs_common/hsi_nfs_inode.c`.

## 7. Mount

`hsfs_do_mount()` (`lib/hsfs_nfs.c`) creates the libnfs context, sets
autoreconnect and calls `hsi_nfs4_mount()`, which remembers the server for
reconnects and calls `h4_mount()`: connect to port 2049, then one COMPOUND
`PUTROOTFH`, `LOOKUP` for each component of the export path (`..` is
`LOOKUPP`), `GETFH`, `GETATTR`. The root file handle and attributes come from
that reply; the root inode is built from them. Everything else is
`hsi_nfs4_fill_super()`:

* selects v4 (`sb->version`, `sop`, `nops`) and keeps the libnfs context in
  `sb->private`;
* defaults like NFSv3: `acregmin/max` 3/60, `acdirmin/max` 30/60, `namlen` 255
  (replaced by the server's `maxname` at the first `statfs`), block size from
  `hsfs_block_size()`, `rsize`/`wsize` from the server limits clamped to
  4 KiB..128 KiB (64 KiB if libnfs reports none);
* gets the root attributes with an own `GETATTR` and decodes them with
  `decode_attrs()`.

Unmount (`hsfs_do_unmount()`) stops the lease thread (`hsi_nfs4_shutdown()`)
and destroys the libnfs context. NFSv4 has no mount protocol to undo.

## 8. State model

FUSE `open(ino)` has no name, but NFSv4.0 `OPEN` is `PUTFH(parent) OPEN(name)`
(`CLAIM_FH` would remove the need, but it is NFSv4.1 only). There were three
options: read and write with the **anonymous stateid** and no `OPEN` at all
(stateless like NFSv3, but no open state, the permission is checked per request
and a server may refuse it for `WRITE`); remember `(parent fh, name)` per inode
and `OPEN` by name (real state, but the name can go stale); or the second with
verification and the first as the fallback. The third is built.

**Names and `GETFH` verification.** `lookup`, `readdirplus` and the create
operations record the parent handle and name in the inode (`pfh`, `pname`).
`open` sends `OPEN` by that name and compares the file handle of the reply
(`GETFH`) with the inode's handle. On a mismatch (the name now means another
file) the open just made is closed again; on `ENOENT` or `ESTALE` (the name was
renamed or removed) there is nothing to close. In both cases the file is used
with the anonymous stateid, which `nfsd` accepts for reads and writes. `EACCES`
is returned as it is. A rename does not update the remembered name; the next
lookup does. A file that was created through FUSE `create` gets its stateid
straight from `OPEN(CREATE)` and does not need the name; a hard-linked file
keeps whichever name was seen last. A file never seen under a name (no lookup)
is opened anonymously.

**Client ID.** The first `OPEN` runs `SETCLIENTID` and `SETCLIENTID_CONFIRM`
(callback address `0.0.0.0.0.0` and program 0: there is no callback channel, so
the server grants no delegations) and reads `lease_time` (attribute 10; 90 s if
that fails, at least 4 s). The client-id string
(`nfs-fuse/<host>/<pid>/<time>/<n>`) is created once per process and reused
whenever the client ID is set up again; that lets a restarted server match us
to the client it knew.

**Lease.** A thread sends `RENEW` every lease/2 while any file is open
(`nopen > 0`). It goes through the same RPC lock, so it also keeps the lease
alive when the mount is idle. When the server answers `EXPIRED` or
`STALE_CLIENTID` the client ID is dropped and a client *generation* counter is
bumped; every stateid carries the generation it belongs to, and one of an
older generation is dead.

**Open-owner and sequence id.** One open-owner per client ID generation (a new
one after a lost client ID or an unknown outcome). Every `OPEN`,
`OPEN_CONFIRM` and `CLOSE` carries the owner's `seqid`, which must be
strictly sequential; one lock (`st.lock`) is held from building the request to
reading the reply. The `seqid` is consumed by every reply except
`STALE_CLIENTID`, `STALE_STATEID`, `BAD_STATEID`, `BAD_SEQID`, `BADXDR`,
`RESOURCE`, `NOFILEHANDLE` and `MOVED` (RFC 7530 section 9.1.7). `DELAY` and
`GRACE` do consume it, so a retry rebuilds the request with the next one. No
reply at all (connection lost, timeout) or `BAD_SEQID` means the owner is
replaced and the `seqid` starts from 0 again. The first open by a new owner
needs `OPEN_CONFIRM` (`OPEN4_RESULT_CONFIRM`). `OPEN` asks for `share_deny`
none and `share_access` from the open flags (read, write or both).

**Stateid records.** All opens of one file by our single open-owner share one
stateid on the server, whose `seqid` grows with every `OPEN`; a server answers
`OLD_STATEID` to the older value. So each file has one record
(`struct h4_ostate`, keyed by file handle and client generation) holding the
newest stateid, the union of the access modes, the unstable writes and the
recovery state, reference-counted by the open files. Each FUSE `open` or
`create` creates a small `struct h4_file` (`fi->fh`) that points to the record;
the last release sends `CLOSE`. There is no `OPEN_DOWNGRADE`: a file that was
opened read-write stays so.

**Write stability.** `WRITE` is `UNSTABLE4`, except for direct I/O and for a
file without open state (anonymous), which are `FILE_SYNC4`. Each unstable
write is also kept in memory, in the file's record, under its own lock:

* a list of extents (offset, length, data) and the write verifier that the
  `WRITE`s returned;
* when a `WRITE` returns another verifier than the one of the list, the server
  restarted since: the earlier extents are sent again, `FILE_SYNC4`, with the
  anonymous stateid (the open state may be gone too), and the list starts over;
* when `COMMIT` (whole file, offset 0 count 0) returns the same verifier as the
  list, the list is dropped; if not, the extents are sent again as above.

**When it commits.** `fsync(2)` (`.fsync`); `close(2)` (`.flush`, whose error
reaches the closing process); before every size change (`SETATTR` with size, and
`O_TRUNC` in `open`); at the last release, best effort, before `CLOSE`; and
when 4 MB are waiting (this bounds the memory held per file). A file that is
written and closed thus needs one `COMMIT` instead of waiting for the disk
after every `WRITE`. `fsync` and `flush` act on the file's record or, for a
file opened without one, on the record of the inode if another open has it.

**Reads** use the open stateid when the open has read access, else the
anonymous stateid (all zeros), in `rsize` chunks.

**Cache coherence.** `FUSE_CAP_AUTO_INVAL_DATA` is requested, and the kernel
revalidates with the attributes that every reply refreshes. The `change`
attribute of `GETATTR`, `LOOKUP` and `OPEN` replies is compared with the one
we have, and a difference means another client wrote: the kernel is told to
drop the cached data (`fuse_lowlevel_notify_inval_inode`, from a thread of
its own). The attributes of the reply to our own `WRITE` and `SETATTR` are
taken over without the check, as there is no before value for a file.

## 9. Recovery after a server restart or lease expiry

What a restart (or an expired lease) takes away: the connection, the client ID
and with it every stateid. In the order it happens:

1. **Connection.** The transport connects again and resends what is safe to
   resend (section 4).
2. **Grace period.** `NFS4ERR_GRACE` is waited for, without the locks held.
3. **State lost.** `STALE_CLIENTID`, `EXPIRED`, `STALE_STATEID`, `BAD_STATEID`
   and `OLD_STATEID` (and a `GRACE` on a request with an open stateid) make
   `h4_state_lost()` true for the thread. `READ`, `WRITE` and the `SETATTR` of an
   `O_TRUNC` open then mark the file's record stale and ask `file_sid()` again;
   that calls `os_recover()` (one thread does it, the others wait on the
   record's lock) and the request is repeated, at most 3 times. A record is also
   found stale when the client ID was replaced by the lease thread or by the
   recovery of another file (the generation changed).
   `OLD_STATEID` from a request that used a stateid older than the record's
   (another open made the stateid newer after we copied it) is repeated with
   the newer one, without recovery.
4. **Recovery of one file** (`h4_reclaim()`). A new client ID if needed
   (`SETCLIENTID` with the same client-id string as before), then `OPEN` with
   `CLAIM_PREVIOUS` and the access modes of all opens of the file. A server
   that does not allow it (`NO_GRACE`, `RECLAIM_BAD`, `RECLAIM_CONFLICT`,
   `NOTSUPP`; the grace period is over, or it never knew us) gives
   `ENOTRECOVERABLE`, and the file is opened by the name it was last seen under
   (`reopen_by_name()`, which checks that it got the same file handle). If the
   name is gone or belongs to another file the record goes to `anon`: I/O
   continues with the anonymous stateid, as for a file without open state.
5. **Unstable writes** need nothing extra: the verifier check notices the
   restart and resends from the in-memory list with the anonymous stateid.

Recovery is lazy, on the next request of an open file. An idle file is not
reclaimed in the grace period; it is opened by name later. Locks are not
recovered (there are none).

## 10. Files removed while open, and the OPEN/CLOSE race

**Silly rename** is the same for NFSv3 and NFSv4 and lives in the FUSE layer
(`fuse/hsx_fuse_silly.c`), not in a protocol: the server would delete a file
that is unlinked or overwritten by `rename` while it is open, and every later
request on it would fail with `ESTALE`. `unlink` and `rename` over an existing
name look the victim up (only when some file is open at all); a regular file
that is open is renamed to `.nfs<inode><counter>` in its own directory and the
call succeeds; the last `release` removes the hidden name. The file reports
`st_nlink` 0 meanwhile. Only opens by this mount are known. Details are in
[design.md](design.md).

**The OPEN/CLOSE race.** All opens of a file share one stateid on the server
and the last `CLOSE` ends it. An `OPEN` that the server executed between our
decision to close (last reference gone) and the `CLOSE` itself got its stateid
killed: every later `READ` and `WRITE` of that open failed with `BAD_STATEID`,
recovery tried a reclaim (`NO_GRACE`) and opened by name again, in a loop, and
in the end gave `EIO`. An `OPEN` (up to the record of its result) and a `CLOSE`
(from the last reference to the reply) now exclude each other (`open_lock`).

## 11. Errors

`nfsstat4` is mapped to errno in one table in `hsi_nfs4_rpc.c`:
`STALE`/`BADHANDLE`/`FHEXPIRED`/`BAD_COOKIE`/`NOT_SAME` to `ESTALE`, `NOTSUPP`/
`ATTRNOTSUPP` to `ENOTSUP`, `SYMLINK` to `ELOOP`, `BADOWNER`/`BADNAME`/
`BADCHAR` to `EINVAL`, `FILE_OPEN` to `EBUSY`, `OPENMODE` to `EBADF`, `DELAY`/`GRACE`/`LOCKED` to `EAGAIN` (after the retries
above), and `EIO` for anything unknown, state errors included (the caller
decides whether to recover, section 9). `nfsd` answers a
rename of a directory onto a non-empty one with `EEXIST`; POSIX allows that or
`ENOTEMPTY`.

## 12. Concurrency

* `rpc_lock` serializes COMPOUNDs (section 4).
* `st.lock` (client ID, open-owner sequence id, lease state) is held across
  `OPEN`, `OPEN_CONFIRM` and `CLOSE`, so that sequence ids are used in order,
  and takes `rpc_lock` inside it. It is dropped while waiting for `DELAY` and
  `GRACE`.
* `open_lock` (recursive) excludes `OPEN` and the closing of a record
  (section 10).
* `ostate_lock` protects the table of records; `wlock` (per record) protects the
  unstable writes and is held across a `WRITE`; `rlock` (per record) serializes
  recovery; `name_lock` protects the remembered names. The last three are short
  or, for `wlock` and `rlock`, held only for one file, and never held while
  waiting for a `GRACE`.
* The lease thread takes the same locks as any request.

One RPC in flight caps throughput at one `wsize` (or `rsize`) per round trip.
Pipelining (several async calls outstanding, one event-loop thread) would
remove that and the lock of the lease thread; it is not built.

## 13. Design decisions

| Decision | Alternatives | Why |
|---|---|---|
| libnfs as transport only, COMPOUNDs built here | libnfs' path based NFSv4 API; another library | FUSE works on inodes and handles, see section 2 |
| Public libnfs API only, no copied files | a private copy of libnfs' `nfs_v4.c` | private structures tied the build to one exact libnfs version; the mount is 60 lines of public calls |
| A table of function pointers per mount | `if (version == 4)` in every handler | one place to extend; NFSv3 untouched |
| Two translation units split on libnfs' XDR types | `#define` tricks to rename types | fragile; the split also gives a clean interface |
| Own `GETATTR` for the root at mount | libnfs' `fattr` | its `valid` bits are not set the way the inode layer expects |
| Remember the name, verify with `GETFH`, anonymous stateid as the fallback | anonymous stateid only; `OPEN` by name without checking | a reused name would silently open the wrong file; anonymous only has no open state and leaves nothing to recover |
| Own client ID and open-owner | reuse libnfs' state | it is private to libnfs and is not part of the public API |
| One shared stateid record per file | one stateid per FUSE open | the server has one stateid per (owner, file); separate records get `OLD_STATEID` |
| `UNSTABLE` writes, kept until `COMMIT` | `FILE_SYNC` for every write | waiting for the disk on every `WRITE`; the list is bounded at 4 MB per file |
| Numeric owner strings | `name@domain` through the passwd database | works with `nfsd` and `AUTH_SYS` without idmapd; needs idmapping off |
| Lazy, per-file recovery | reclaim everything after a restart | simple; idle files cost nothing; the by-name reopen covers the grace period being over |
| `.` and `..` with increasing offsets | two large offsets for the dots | newer kernels dropped entries when offsets went backwards |

## 14. Testing

The NFSv4 tests in `tests/` need root, `/dev/fuse`, `fusermount3` and a
running Linux NFS server, and skip (exit 77) when those are missing. CI runs
them against libnfs 5.0.2 and libnfs master.

| Test | What it covers |
|---|---|
| `t0010`, `t0011` | command line and a fake mount; need no server |
| `t0012-nfs4-readonly` | lookup, getattr, readdir(plus), readlink, read, statfs, errors, concurrent reads |
| `t0013-nfs4-tree-compare` | a large awkward tree compared with the export: listing, attributes, contents, random reads, parallel readers |
| `t0014-nfs4-namespace` | mkdir, rmdir, symlink, link, unlink, rename, mknod, chmod, chown, truncate, utimes, POSIX errors, checked on the server side |
| `t0015-nfs4-write` | create, write, read back, append, truncate, `O_EXCL`, several opens of one file, rename and unlink of an open file, large writes |
| `t0016`, `t0017` | the C and the Rust pjdfstest on an NFSv4 mount (submodules) |
| `t0018`, `t0019` | the mount helper and `make install` |
| `t0020-nfs4-unstable` | `UNSTABLE` writes and `COMMIT` with the server's operation counters, and the verifier resend (`NFS_FUSE_TEST_FLIP_VERIFIER=n` makes the first `n` `COMMIT`s return another verifier) |
| `t0022-nfs4-restart` | stops and starts `nfsd` with short lease and grace times three times with files open: I/O inside the grace period, after it, and on a file renamed in between |
| `t0023-xfstests` | a list of generic xfstests on an NFSv4 mount (submodule) |
| `t0024-silly-rename` | files removed while open, NFSv4 and NFSv3 |
| `t0025-nfs4-open-race` | many processes opening and closing one file while another reads and writes it |

(`t0021` is the NFSv3 test.)

## 15. Known limitations

1. One RPC in flight, and one mount per process (the lock and the state are
   statics).
2. No locking (`getlk`/`setlk`), delegations, `OPEN_DOWNGRADE`, NFSv4 ACLs,
   xattrs or Kerberos; the callback address is empty and the server never
   offers a delegation.
3. The anonymous stateid is used for reads and writes when a file has no open
   state (never seen under a name, or the name is stale) and for `SETATTR`.
   Linux `nfsd` accepts it; other servers are untested.
4. `O_TRUNC` with no usable name is done with the anonymous stateid.
5. Numeric owner strings need a server with idmapping off (section 5).
6. A mount point inside the export (a different `fsid`) is not treated
   specially.
7. Unstable data is held in memory (up to 4 MB per file) until committed; a
   crash of nfs-fuse in between loses it, as a crash of the Linux client would.
8. The hidden file of a silly rename stays behind if the daemon dies before the
   last close, and a file open by another client is removed as before.
9. Recovery is lazy; a server that never allows reclaim and has renamed or
   removed the file leaves the file on the anonymous stateid.
10. The cookie verifier lives on the directory inode, see section 6.
11. Only the NFSv4.0 protocol is spoken; libnfs 8.x features (4.1, 4.2,
    Kerberos) are not used.
