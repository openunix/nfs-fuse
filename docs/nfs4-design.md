# NFSv4 in nfs-fuse: design (draft for review)

This document has two parts that are meant to be reviewed together:

* **Part 1: as built.** What is already on `main` (`1b3f4a0` dispatch layer,
  `2996d0e` read-only NFSv4), why it is shaped the way it is, and where it is weak.
* **Part 2: write support (proposal).** What comes next. Nothing in Part 2 is
  implemented.

Section numbers refer to the part they are in.

---

# Part 1: As built (read-only NFSv4.0)

## 1. Why not just use libnfs' NFSv4 API

The project depends on libnfs 5.0.3, and `lib/nfs_v4.c` is an imported copy of
its NFSv4 client. Every operation there takes a **path** and re-walks it from the
root (`nfs4_lookup_path_async`, 25 call sites). FUSE's low-level API works on
**inodes**: `lookup(parent_ino, name)`, `readdir(dir_ino, cookie)`,
`getattr(ino)`. There is no "(parent handle, name)" call, so a FUSE filesystem
on top would need a path per inode, which breaks on rename and hard links and
costs a full path walk per operation.

Decision: use libnfs only as **transport** (connection, `rpc_nfs4_compound_async2`,
the event loop) and mount setup, and build the operations ourselves as COMPOUNDs
on file handles (`PUTFH` + op).

## 2. Architecture

```
 FUSE kernel
     |
 fuse/hsx_fuse_*.c          unchanged FUSE handlers
     |   HSFS_NOP(sb, op, ...)
 sb->nops  (struct hsfs_nfs_ops)         <- chosen at mount time
     |                          \
 nfs3/hsi_nfs3_*.c         nfs4/hsi_nfs4.c       attribute decoding, glue to the inode layer
 (Sun RPC, tirpc)               |                no libnfs types
                           nfs4/hsi_nfs4_rpc.c   COMPOUND building/parsing, event loop
                                |                no hsfs types
                              libnfs (-lnfs)
```

Shared by both protocols: the inode layer (`nfs_common/hsi_nfs_inode.c`, `lib/hsfs_inode.c`),
which is keyed by file handle and `fileid` and already works for NFSv4
(`NFS_MAXFHSIZE` is 128 in both).

**The two-file rule.** libnfs' XDR header (`libnfs-zdr.h`) redefines `CLIENT`,
`svc_req` and `SVCXPRT`, which libtirpc declares too, and both define `nfs_fh3`.
They can never be in one translation unit. So `hsi_nfs4_rpc.c` includes only
libnfs headers and exposes a plain-C interface (raw attribute bytes, handles,
strings: `include/hsi_nfs4_rpc.h`); `hsi_nfs4.c` includes only hsfs headers.
This is enforced by nothing but a comment in `nfs4/Makefile.am`.

## 3. Dispatch layer

`struct hsfs_nfs_ops` (`include/hsfs_nfs_ops.h`) has one function pointer per
operation the FUSE layer needs, plus optional `open`/`release`.
`HSFS_NOP(sb, op, ...)` calls it, or yields `ENOSYS` if the protocol leaves it
`NULL`. `sb->nops` is set in `hsi_fill_super()` (v3) and `hsi_nfs4_fill_super()` (v4).

* All 19 call sites in `fuse/hsx_fuse_*.c` were converted mechanically.
* `open`/`release` use the protocol's handlers only if it has them; otherwise
  the old behaviour (a dummy `fi->fh`) is kept, so NFSv3 is untouched.
* `fi->fh` is passed to `read`/`write` through `hsfs_rw_info.fh`.
* Side effect: the FUSE objects no longer reference `hsi_nfs3_*`, so nothing
  pulled `hsi_nfs3_mount.o` out of its archive before later libraries needed it.
  `fuse/Makefile.am` forces it with `-Wl,-u,nfs3_do_mount` (and the v4 entry
  point). Duplicating the libraries does not work: libtool removes duplicates.

Result: NFSv3 behaviour is unchanged (same smoke results before and after).

## 4. Transport (`hsi_nfs4_rpc.c`)

* One mutex serializes calls: one connection, and libnfs' event loop is not
  thread safe while FUSE runs multi-threaded. **One mount per process** is
  assumed (the lock is a static).
* Each call: `rpc_nfs4_compound_async2`, then poll (100 ms steps) and
  `rpc_service` until the callback fires; 60 s overall limit.
* The reply is only valid inside the callback, so a per-operation handler copies
  what it needs there (attribute bytes, file handle, link text, data).
* On timeout the call is **abandoned**: its record is heap allocated and flagged;
  if the reply arrives later the callback frees it and does not touch the
  caller's (gone) stack data.
* `NFS4ERR_DELAY` and `NFS4ERR_GRACE` are retried (30 times, 200 ms apart).
* `nfsstat4` is mapped to errno in one table (`ESTALE` for stale/bad handle/
  bad cookie, `ENOTSUP` for not-supported, `ELOOP` for `SYMLINK`, `EIO` for
  anything unknown).

## 5. Attributes (`hsi_nfs4.c`)

Requested sets (bitmaps over attribute numbers of RFC 7530):

| Use | Attributes |
|---|---|
| getattr, lookup | type, change, size, fsid, fileid, mode, numlinks, owner, owner_group, rawdev, space_used, time_access, time_metadata, time_modify |
| readdir | type, fileid |
| readdirplus | the getattr set + `filehandle` |
| statfs | files_avail/free/total, maxname, space_avail/free/total |

The decoder walks the returned bitmap in ascending order and fails with `EIO` on
an attribute it did not ask for. It fills `struct nfs_fattr`, setting a `valid`
bit per attribute, because `hsi_nfs_fhget()` and `nfs_update_inode()` key off
those bits. `mode` combines the permission bits with the S_IFMT type from `type`.

Owner/group arrive as strings: a number, `uid@domain`, or `name@domain`. Numbers
are used as is; names go through `getpwnam_r`/`getgrnam_r` with the domain
stripped; unknown names become 65534. (The write side needs the reverse mapping,
see Part 2.)

## 6. Operations

| Op | COMPOUND | Notes |
|---|---|---|
| getattr | `PUTFH, GETATTR` | refreshes the inode, then `hsfs_generic_fillattr()` |
| lookup | `PUTFH, LOOKUP, GETFH, GETATTR` | `.` omits LOOKUP, `..` uses `LOOKUPP`; result goes through `hsi_nfs_fhget()` |
| readdir | `PUTFH, READDIR` | cookie is FUSE's `off`; entries carry `d_type` from the type attribute |
| readdirplus | same + `filehandle` attr | no LOOKUP per entry; falls back to LOOKUP if the server omits the handle |
| readlink | `PUTFH, READLINK` | |
| access | `PUTFH, ACCESS` | `ACCESS4_*` and `ACCESS3_*` have identical values, so FUSE's existing mask is passed through; `EACCES` if a supported, requested bit is not granted |
| statfs | `PUTFH, GETATTR` | fills the same `sb` fields the v3 path fills |
| read | `PUTFH, READ` | **anonymous stateid** (zeros), `rsize` chunks |

READDIR sizing: `dircount` = FUSE buffer size, `maxcount` = 2x (4x for plus),
each clamped (1 KiB to 1 MiB, with a floor of 8 KiB / 32 KiB for `maxcount`).
The cookie verifier is kept in `nfs_inode->cookieverf` of the directory and sent
only for non-zero cookies.

## 7. Mount integration

`hsfs_do_mount()` (lib/hsfs_nfs.c) still uses libnfs `nfs_mount2()` to connect
and to learn the root file handle; the rest moved into `hsi_nfs4_fill_super()`:

* selects v4 (`sb->version`, `sop`, `nops`), keeps the libnfs context in `sb->private`;
* defaults like v3: `acregmin/max` 3/60, `acdirmin/max` 30/60, `namlen` 255
  (replaced by the server's `maxname` at the first `statfs`), block size from
  `hsfs_block_size()`, `rsize`/`wsize` from the server limits clamped to
  4 KiB..128 KiB;
* **fetches the root attributes with its own GETATTR** instead of using the
  `nfs_fattr` libnfs' mount call fills, and builds the root inode from them.

Before this, a v4 mount that got past `-f` (fake mount) dereferenced
`sb->sop == NULL`. The old `t0011` test only passed because it stops before that.
Unmount now destroys the libnfs context.

## 8. Testing and results

* `tests/t0012-nfs4-readonly.sh` (14 checks; skips with 77 without a server):
  tree listing, 201-entry directory, content hashes, readlink, attributes
  against the server, ENOENT, statfs, offset read, concurrent reads.
* Same checks as a manual smoke test: NFSv4 12/12; NFSv3 11/12 before **and**
  after (the one failure is pre-existing, see 9).
* `make check`: 3/3.

## 9. Known limitations and weak spots

1. ~~`.` and `..` are missing from listings~~ Fixed in W1 (Part 2, section 10).
2. ~~Writes return `ENOSYS`~~ Writes and file creation now return `EROFS` until W2.
3. Reads use the anonymous stateid: not spec-ideal, accepted by Linux `nfsd`,
   other servers unverified.
4. Global lock: one RPC in flight; the lock is a static, so one mount per process.
5. The cookie verifier lives on the directory inode, so two concurrent listings
   of the same directory share it. Harmless unless the directory changes between
   them (then `ESTALE`).
6. A mount point inside the export (different `fsid`) is not treated specially.
7. No attribute cache of our own: every `getattr` goes to the server (the kernel
   caches using `acregmin`/`acdirmin`).
8. Pre-existing and not touched: on an NFSv3 mount, listing the root directory
   returns nothing (`find` sees only `.`), while subdirectories list fine. NFSv4
   does not have this problem.

## 10. The libnfs copy, and how it is built

Details and file list: `README.libnfs` in the repository root. Summary:

* **What is copied.** Nine files from libnfs 5.0.3 (commit `64c22dc`), with
  upstream's paths kept: `lib/nfs_v4.c`, `lib/libnfs-sync.c`, `lib/libnfs.c`,
  `lib/init.c`, `include/libnfs-private.h`, `include/libnfs-multithreading.h`,
  `include/slist.h`, `nfs/libnfs-raw-nfs.h`, `nfs4/libnfs-raw-nfs4.h`. Six are
  byte-identical to the tag.
* **What we changed.** About 190 lines in three files, all for the mount path:
  `nfs4_mount_async2()` and `nfs4_dec_getattr()` in `nfs_v4.c`, `nfs_mount2()`
  and `try_mount()` in `libnfs-sync.c`, and one rename in `libnfs-private.h`.
  They return the root file handle and attributes, which the public API does not.
* **What is built.** Only `nfs_v4.c` and `libnfs-sync.c`, into `libnfsi.a`
  (`lib/Makefile.am`). The rest of libnfs (RPC layer, XDR, NFSv3) comes from the
  installed library, linked with `-lnfs`; `configure.ac` checks for
  `rpc_nfs4_compound_async2`.
* **Consequence: the installed library must be exactly 5.0.3.** The copied code
  uses libnfs' private structures (`struct rpc_context`, `struct nfs_context`).
  Building against Ubuntu's libnfs 5.0.2 compiles and links, then every NFSv4
  mount segfaults at start (tried in a CI branch, PR #2, closed). So CI builds
  the 5.0.3 tag from source.
* **CI changes this needed.** Building libnfs 5.0.3 on current `ubuntu-latest`
  needs `-DCMAKE_POLICY_VERSION_MINIMUM=3.5` (CMake 4) and
  `-DCMAKE_C_FLAGS="-include sys/uio.h"` (newer gcc rejects the implicit
  `writev`). The workflow also starts `nfs-kernel-server` before `make check`,
  and `make check` / `make distcheck` run with `VERBOSE=1`.
* **Tests in CI.** t0012 accepts `nfs-server` or `nfs-kernel-server`, and
  re-runs itself under `sudo -n` when not root. Running it in CI exposed that
  the fattr debug log printed nanoseconds without zero padding, which made t0011
  fail about one run in ten; fixed with `%09ld`.
* **Not synced with upstream, on purpose.** A trial three-way merge to 8.1.0
  gave 5 conflicts (4 in `nfs_v4.c`, 1 in `libnfs-sync.c`); 198 upstream commits
  touch these files; and 8.x expects newer versions of files we do not copy, so
  it would also force a newer installed libnfs. The gain (NFSv4.1/4.2, Kerberos)
  is not needed by the NFSv4.0 client.
* **Direction.** The mount handshake in `nfs_v4.c` is the main thing keeping
  libnfs in the build. Part 2 needs our own client-ID state anyway (its
  section 4); replacing libnfs' transport and mount with our own is the way to
  drop the dependency, and is not proposed in this document.

## 11. Decision log

| Decision | Alternatives | Why |
|---|---|---|
| libnfs as transport only | path-based libnfs API; another library | see 1 |
| Table of function pointers per mount | `if (version == 4)` in every handler | one place to extend; v3 untouched |
| Two translation units split on the XDR clash | `#define` tricks to rename types | fragile; the split also gives a clean interface |
| Own GETATTR for the root | trust libnfs' `fattr` | its `valid` bits are not set the way the inode layer expects, and it was never exercised |
| Keep the libnfs 5.0.3 copy, do not sync to 8.x | merge to 8.1.0; distro `libnfs-dev` | see 10: private structs tie it to one exact version; 8.x gains nothing for v4.0 |
| Anonymous stateid for reads | `OPEN` by remembered name | state is deferred to Part 2 where writes force it |

---

# Part 2: Write support (proposal)

Status: **W1 is implemented on this branch** (section 10); W2 to W4 are still
proposals and nothing in sections 3, 4, 6 and 7 is implemented.

## 1. Goals and non-goals

Goals

* Everything the FUSE ops table already routes (`create`, `mkdir`, `mknod`,
  `symlink`, `link`, `unlink`, `rmdir`, `rename`, `setattr`, `write`) works over
  NFSv4.0 against Linux `nfsd`, with the same POSIX behaviour as the NFSv3 path.
* Real NFSv4 open state, so that later work (locks, delegations, 4.1) has
  somewhere to live.
* Each step is shippable: tests pass and `main` stays usable after every PR.

Non-goals (deliberately later)

* NFSv4.1 (sessions, `CLAIM_FH`), pNFS.
* Byte-range locks (`getlk`/`setlk`), delegations, ACLs, xattrs.
* Server-reboot **recovery** beyond failing cleanly (see 6).
* Performance work beyond correctness (one RPC in flight today, see 7).

## 2. Where we start

* All v4 operations are COMPOUNDs on file handles (`PUTFH` + op) in
  `nfs4/hsi_nfs4_rpc.c`; `hsi_nfs4.c` decodes attributes and talks to the inode
  layer. Calls are serialized by one lock (one connection, libnfs' event loop
  is not thread safe).
* Reads use the **anonymous stateid**; no open state exists.
* libnfs' mount code established a client ID (`SETCLIENTID` + confirm) but
  **never renews its lease**. We cannot rely on it for anything that holds state.
* `write`, `create`, ... are `NULL` in `hsi_nfs4_ops`, so they return `ENOSYS`.
* Not registered in `hsfs_oper` at all: `flush`, `fsync`, `releasedir`,
  `fsyncdir`, `getlk`/`setlk`. The NFSv3 write path sends `UNSTABLE` writes and
  never sends `COMMIT` (existing gap; not fixed here, but noted in 5).

## 3. The central problem: FUSE `open` has no name

NFSv4.0 `OPEN` is `PUTFH(parent) OPEN(name)`. FUSE `open(ino)` gives only an
inode. (`CLAIM_FH` would fix this but is NFSv4.1-only.)

| Option | How | Pros | Cons |
|---|---|---|---|
| A. Anonymous stateid for all I/O | no `OPEN` | trivial, stateless like v3 | Linux `nfsd` accepts it for reads (verified); for `WRITE` it is **not yet verified**, and other servers may refuse it; permission checked per `WRITE`, not at open; no open-state semantics, so locks/delegations later are blocked |
| B. Remember `(parent fh, name)` per inode, `OPEN` by name | record at lookup / readdirplus / create | real state, spec-compliant | name can go stale (rename, unlink, name reused by another file) |
| **C. B, verified, with A as fallback** | after `OPEN` do `GETFH` and compare with the inode's handle; mismatch -> `CLOSE` and fall back | handles stale names safely; works for hard links | slightly more code |

**Recommendation: C.** The `GETFH` comparison is what makes B safe: without it
a reused name would silently open the wrong file. Files created through FUSE
`create` get their stateid straight from `OPEN(CREATE)`, so they never need the
name. `rename` updates the remembered name; hard links keep whichever name was
seen last, which is as good as any.

Fallback A on mismatch is acceptable for reads and for writes on Linux `nfsd`;
for other servers it degrades to `ESTALE`. This is a known limit until 4.1.

## 4. State model

* **Client ID.** Establish our own (`SETCLIENTID`, `SETCLIENTID_CONFIRM`) when
  the first state is needed, instead of reaching into libnfs' private structs
  (we pin libnfs 5.0.3, but its layout is not our API). Needed again for recovery.
* **Lease.** Read `lease_time` (attr 10). A renew thread sends `RENEW` every
  lease/2 **only while open state exists**; it takes the same RPC lock, so it
  also keeps the lease alive when the mount is idle. Any other successful
  state-using op renews implicitly, so the thread skips a tick when it was just
  active.
* **Open owner.** One open-owner for the whole mount. `seqid` increments per
  `OPEN` / `OPEN_CONFIRM` / `CLOSE` / `OPEN_DOWNGRADE` and must be strictly
  sequential. The global RPC lock gives this for free, but retries
  (`DELAY`/`GRACE`) must not double-increment: **to verify against RFC 7530
  section 9.1.7 before coding** (which errors advance the seqid).
* **Open file object**, one per FUSE `open`/`create`, pointed to by `fi->fh`:
  `{ stateid, fh, access mode, inode ref }`. Created by `open`/`create`, freed by
  `release` after `CLOSE`. Per-FUSE-open rather than per-inode sharing like the
  Linux client: simpler, more `OPEN`s on the wire. Revisit if it matters.
* `OPEN` requests `share_access` from `fi->flags` (read / write / both),
  `share_deny` none, and asks for **no delegation** (`OPEN4_SHARE_ACCESS_WANT_NO_DELEG`
  is 4.1; in 4.0 we simply never implement the callback channel, so the server
  will not grant one).
* If the reply has `OPEN4_RESULT_CONFIRM`, send `OPEN_CONFIRM` and use its stateid.

## 5. Operations

Every mutating compound ends with `GETATTR` of the object (and of the parent
directory when the namespace changed) so the inode cache is refreshed without
another round trip.

| FUSE op | COMPOUND |
|---|---|
| `open` | `PUTFH parent, OPEN(name, NOCREATE), GETFH, GETATTR` (+ `OPEN_CONFIRM`) |
| `create` | `PUTFH parent, OPEN(name, CREATE GUARDED for O_EXCL / UNCHECKED, mode), GETFH, GETATTR` (+ confirm) |
| `release` | `PUTFH fh, CLOSE(stateid)` |
| `write` | `PUTFH fh, WRITE(stateid, off, stable, data), GETATTR`, chunked by `wsize` |
| `mkdir` | `PUTFH parent, CREATE(NF4DIR, name, mode), GETFH, GETATTR` |
| `symlink` | `PUTFH parent, CREATE(NF4LNK, name, target), GETFH, GETATTR` |
| `mknod` | `PUTFH parent, CREATE(NF4BLK/CHR + specdata, NF4SOCK, NF4FIFO)`; regular files via `create` |
| `unlink`, `rmdir` | `PUTFH parent, REMOVE(name)`; FUSE has two ops but `REMOVE` does both, so check the type first to return `EISDIR`/`ENOTDIR` (not atomic; same race as v3) |
| `rename` | `PUTFH src, SAVEFH, PUTFH dst, RENAME(old, new)`, then update the remembered name |
| `link` | `PUTFH file, SAVEFH, PUTFH newparent, LINK(name)` |
| `setattr` | `PUTFH fh, SETATTR(stateid, attrs), GETATTR`; stateid is the open one for truncate if there is one, else anonymous |

Details that need a decision or a check on the lab server:

* **Owner/group strings.** Reads already accept `uid`, `uid@domain` and
  `name@domain`. For `SETATTR`/`CREATE` we must produce one. Proposal: numeric
  string when there is no passwd/group entry, otherwise `name@domain` with the
  domain from `idmapd.conf`. *Check what Linux `nfsd` accepts with idmapping off.*
* **Time attributes.** `time_access_set` / `time_modify_set` take either
  "server time" or a client time; map `UTIME_NOW` to server time.
* **Unlink of an open file.** Linux `nfsd` keeps the object alive while state
  exists, so no client-side "silly rename". A server that answers
  `NFS4ERR_FILE_OPEN` would need one; out of scope, error is passed through.
* **Write stability.** Phase 1 sends `FILE_SYNC`: correct and simple, and
  `flush`/`fsync` then have nothing to do (we still register them so they return
  success). Phase 2 adds `UNSTABLE` + `COMMIT` with write-verifier tracking: the
  client must keep unstable data until committed and resend if the verifier
  changes.

Cache coherence: `OPEN`'s `GETATTR` returns `change`; if it differs from the
cached value, set `fi->keep_cache = 0` (close-to-open). `FUSE_CAP_AUTO_INVAL_DATA`
is already requested.

## 6. Errors and recovery

* Phase 1 does **not** recover from a server restart. `STALE_CLIENTID`,
  `STALE_STATEID`, `BAD_STATEID`, `EXPIRED` mark the open handle dead; further
  I/O on it returns `EIO` and logs once. New opens work after we re-establish the
  client ID.
* `DELAY`/`GRACE` are already retried by the transport.
* Phase 3 adds real recovery: re-`SETCLIENTID`, reclaim opens with
  `CLAIM_PREVIOUS` inside the grace period, else re-open by name (section 3).

## 7. Concurrency and performance

One RPC in flight: the lock that makes libnfs safe also serializes every
`WRITE`. Fine for correctness; it caps throughput at one `wsize` per round trip.
Pipelining (several async calls outstanding, one event-loop thread, requests
queued and completed by callback) is the obvious follow-up and would also remove
the lock from the renew thread. Not part of this design.

## 8. Milestones

Metadata first because it needs no open state, which de-risks the rest.

| # | Scope | Test |
|---|---|---|
| W1 (**done**) | `mkdir`, `rmdir`, `unlink`, `symlink`, `link`, `rename`, `mknod`, `setattr` (anonymous stateid for truncate); `EROFS`/`ENOSYS` cleanup; `.` and `..` in listings | `t0014`: create/remove/rename trees, attributes, errors (the row said `t0013`; that test already exists) |
| W2 (**done**) | client ID, lease renewal, open-owner seqid, `OPEN`/`OPEN_CONFIRM`/`CLOSE`, `create`, `open`, `release`, `write` with `FILE_SYNC`, `flush`/`fsync`; name tracking with `GETFH` verification | `t0015`: write/read back, append, truncate, O_EXCL, rename/unlink while open (the row said `t0014`) |
| W3 (**done**) | `UNSTABLE` + `COMMIT` + verifier resend | `t0020`: server counters and a verifier fault hook |
| W4 | restart recovery | `nfsd` restart test |
| later | locks, delegations, 4.1 | |

Beyond our own tests, run a POSIX suite against the mount. `/root/GitWork/xfstests`
is already checked out; `generic/` tests for rename, unlink-while-open, truncate
and permissions are the first targets.

## 9. Questions for the reviewer

1. Is **C** in section 3 acceptable, or should writes stay stateless (A) until 4.1?
2. Own client-ID setup (section 4) versus reusing libnfs' state: OK to take the
   cost of owning it?
3. `FILE_SYNC` first (section 5), or is `UNSTABLE`+`COMMIT` needed from the start?
4. W1 before W2, as proposed, or the other way round?
5. Is it worth fixing the NFSv3 missing-`COMMIT` / missing `flush` now, or leave it?

## 10. W1 as built

Everything in the W1 row of section 8, on the branch of this PR. Files:
`nfs4/hsi_nfs4_rpc.c` (five new COMPOUNDs), `nfs4/hsi_nfs4.c` (attribute
encoding, the operations, `.`/`..`), `nfs_common/hsi_nfs_inode.c` (device
numbers), `tests/t0014-nfs4-namespace.sh` (77 checks).

**COMPOUNDs.** As in section 5, each also returns the attributes it changed, so
the inode cache needs no extra call (a failure to refresh is ignored; it only
costs a later `GETATTR`):

| Operation | COMPOUND |
|---|---|
| `mkdir`, `symlink`, `mknod` (fifo, socket, devices) | `PUTFH dir, CREATE, GETFH, GETATTR(new), PUTFH dir, GETATTR(dir)` |
| `unlink`, `rmdir` | `LOOKUP`+`GETATTR` for the type, then `PUTFH dir, REMOVE, GETATTR(dir)` |
| `rename` | `PUTFH src, SAVEFH, PUTFH dst, RENAME, GETATTR(dst), RESTOREFH, GETATTR(src)` |
| `link` | `PUTFH file, SAVEFH, PUTFH dir, LINK, GETATTR(dir), PUTFH file, GETATTR(file)` |
| `setattr` | `PUTFH, SETATTR(anonymous stateid), GETATTR` |

`unlink` and `rmdir` cost two round trips because `REMOVE` removes anything and
a compound cannot branch; the type is needed for `EISDIR`/`ENOTDIR`.

**Decisions made while building** (the open points of section 5):

* *Owner and group strings* are sent as the numeric id (`"1234"`). Linux `nfsd`
  accepts that when idmapping is off, which is the default for `AUTH_SYS`; with
  idmapping on, `chown` fails with `NFS4ERR_BADOWNER`, mapped to `EINVAL`.
  Sending `name@domain` is not done.
* *Times* use `time_access_set` / `time_modify_set`: server time for
  `UTIME_NOW`, client time otherwise. The FUSE glue marks an explicit time with
  both `HSFS_ATTR_ATIME` and `HSFS_ATTR_ATIME_SET` and "now" with the first only;
  the NFSv3 code treats the first bit as "now" in every case, so `touch -d` sets
  the server's current time on NFSv3. Not changed here.
* *`.` and `..`*: a v4 server never lists them. They are added at the start of
  a listing, and every offset given to the kernel increases along the listing:
  `.` is offset 1, `..` is 2 and a server cookie `c` is offset `c + 2`; a
  listing resumed at 0, 1 or 2 starts the server's listing from its cookie 0
  (after `.`/`..` as needed). The first version used two huge offsets for the
  dots followed by the server's small ones; kernel 7.0 (the current
  `ubuntu-latest`) then dropped entries from every listing, while the 5.14
  kernel here did not. In `readdirplus` they carry the directory's own inode
  (the kernel ignores their attributes).
* *Regular files.* `create` and `mknod(S_IFREG)` return `EROFS`, and so does
  `write`, until W2 adds `OPEN`. A file that exists can be read, truncated and
  have its attributes changed, but not written.
* *Errors.* New mappings: `BADOWNER`/`BADNAME`/`BADCHAR` to `EINVAL`,
  `FILE_OPEN` to `EBUSY`. `nfsd` answers a rename of a directory onto a
  non-empty one with `EEXIST`, the same as the server's own filesystem; POSIX
  allows `ENOTEMPTY` or `EEXIST`, and the test accepts either.

**Found while testing, outside W1 proper.** Device numbers were never copied
into the inode (the code that did was in an `#if 0` block), so `stat` showed
`0:0` for character and block devices on both NFSv3 and NFSv4. Fixed in
`nfs_common/hsi_nfs_inode.c`.

**Not done in W1:** `setattr` through an open file handle (`fi->fh`) is ignored,
which is correct until W2; there is no recovery from a server restart (section 6).

## 11. W2 as built

The W2 row of section 8: regular files can be created, opened, written and
read with real OPEN state. Choices taken from section 9: **C** for the missing
name, our **own client ID**, **`FILE_SYNC`** writes.

Files: `nfs4/hsi_nfs4_rpc.c` (state machine and the OPEN/CLOSE/WRITE
COMPOUNDs), `nfs4/hsi_nfs4.c` (open files, name tracking), `fuse/hsx_fuse_create.c`
and the new `fuse/hsx_fuse_fsync.c`, `tests/t0015-nfs4-write.sh` (45 checks).

**Client ID and lease.** The first OPEN runs `SETCLIENTID` (callback address
`0.0.0.0.0.0`, so no delegations) and `SETCLIENTID_CONFIRM`, and reads
`lease_time`. A thread sends `RENEW` every lease/2 while any file is open. When
the server answers `EXPIRED`/`STALE_CLIENTID` the client is dropped and a
*generation* counter is bumped; files opened in an older generation fail I/O
with `EIO` and their `CLOSE` is skipped. A restarted server is handled the same
way (no reclaim yet: that is W4).

**Open-owner sequence ids.** One open-owner per process generation. Every OPEN,
OPEN_CONFIRM and CLOSE carries the owner's seqid, serialised by one lock. The
seqid is consumed by every reply except `STALE_CLIENTID`, `STALE_STATEID`,
`BAD_STATEID`, `BAD_SEQID`, `BADXDR`, `RESOURCE`, `NOFILEHANDLE` and `MOVED`
(RFC 7530 9.1.7). `DELAY` and `GRACE` do consume it, so a retry rebuilds the
request with the next one; `COMPOUND` therefore has a no-retry mode and the
OPEN loop does its own retrying. No reply at all means the owner is replaced.
A first open by a new owner needs `OPEN_CONFIRM` (`rflags & 2`).

**One stateid per file.** All opens of a file by our one owner share one
stateid whose seqid grows with each OPEN; a server answers `OLD_STATEID` to the
older value. So each file has one shared record (`struct h4_ostate`, keyed by
file handle) holding the newest stateid, reference-counted by the open files;
the last release sends `CLOSE`. (Found by test: three descriptors on one file.)

**Names (option C).** `lookup`, `readdir_plus` and the create operations record
the parent handle and name in the inode (`pfh`, `pname`). `open` sends
`PUTFH dir, OPEN(NOCREATE, name), GETFH, GETATTR` and compares the returned
handle with the inode's. On a mismatch (the name now means another file) or
`ENOENT`/`ESTALE` (renamed or removed) it drops that open and uses the
anonymous stateid for this file instead. A rename does not update the name; the
next lookup does. `EACCES` is returned as it is. Verified on the server through
`/proc/fs/nfsd/clients/*/states`: opens of looked-up and created files show as
`open` state.

**Create.** `create` uses `OPEN(CREATE)`: `GUARDED` for `O_EXCL`, otherwise
`UNCHECKED` (with size 0 for `O_TRUNC`), plus the mode. `mknod` of a regular
file is the same call followed by a `CLOSE`.

**`O_TRUNC` on open.** libfuse tells the kernel the filesystem truncates
atomically, so `open` receives `O_TRUNC` and must truncate itself: a `SETATTR`
of size 0 with the new stateid (found by test).

**Write and fsync.** `WRITE` is `FILE_SYNC4`, at most `wsize` per call, followed
by `GETATTR`; a short count is returned to the FUSE loop, a zero count is `EIO`.
The libnfs request buffer must be sized for the payload (`alloc_hint`), or
writes over about 3.5 KB fail. Since every write is stable, `fsync` has nothing
to do and returns 0 (NFSv3 still has no `fsync`: `ENOSYS`).

**Limits.** All COMPOUNDs still go through one lock;
no `OPEN_DOWNGRADE` (a file stays open read-write once opened that way); the
NFSv3 `COMMIT`/`flush` problems are untouched.

## 12. W3 as built

`WRITE` is `UNSTABLE4` (except for direct I/O and for a file without open
state, which stay `FILE_SYNC4`). What the server has not committed yet is
kept in the file's open-state record (`struct h4_ostate`, shared by all opens of
the file), under its own lock:

* a list of extents (offset, length, data), and the write verifier the
  `WRITE`s returned;
* when a `WRITE` returns another verifier than the one in the list, the server
  restarted since: the earlier extents are sent again, `FILE_SYNC4`, with the
  anonymous stateid (the open state may be gone too), and the list starts over;
* when `COMMIT` (whole file, offset 0 count 0) returns the same verifier as the
  list, the list is dropped; if not, the extents are sent again as above.

**When it commits.** `fsync(2)` (`.fsync`), `close(2)` (a new FUSE `.flush`,
whose error reaches the closing process), before every size change (`SETATTR`
with size, and `O_TRUNC` in `open`, so that a resend cannot bring back
truncated data), at the last release (best effort, before `CLOSE`), and when
4 MB are waiting (bounds the memory used).

**What it costs and gives.** A file written and closed needs one `COMMIT`
instead of waiting for the disk after every `WRITE`; the data is kept in memory
until then (at most 4 MB per file).

**Test hook.** `NFS_FUSE_TEST_FLIP_VERIFIER=n` makes the first `n` `COMMIT`s
return a different verifier (as after a restart). `t0020` uses it, and the
counters in `/proc/net/rpc/nfsd` (`proc4ops`: operation 5 is `COMMIT`, 38 is
`WRITE`) to see how many calls the server got.

**Limits.** NFSv3 is untouched. `.flush` is only implemented for NFSv4.

## 13. W4 as built: recovery after a server restart

What a restart (or an expired lease) takes away: the connection, the client ID
and with it every stateid. What we do, in the order it happens:

* **Connection.** When the socket is dead (`rpc_service` fails) the transport
  disconnects and connects again to the mount's server (up to 60 s, the server
  may need a moment), then sends the request again. Only requests that are safe
  to resend are resent; an `OPEN` or `CLOSE` carries a sequence number, so it
  is not: it fails with an unknown outcome and the open-owner is replaced
  (section 6).
* **Waiting for the grace period.** `NFS4ERR_GRACE` is retried for up to 150 s
  (it used to be 6 s) and `NFS4ERR_DELAY` for 6 s; the RPC lock and the state
  lock are released while waiting, so other requests, reclaims among them, go
  through. A request that carries a stateid from an `OPEN` and gets `GRACE`
  is not waited for: the server in its grace period says so for a stateid from
  before its restart, and the right answer is to reclaim.
* **State lost.** `STALE_CLIENTID`, `EXPIRED`, `STALE_STATEID`, `BAD_STATEID`
  and `OLD_STATEID` (and the case above) make `h4_state_lost()` true for the
  thread. `READ`, `WRITE` and the `SETATTR` of an `O_TRUNC` open then mark the
  file's open-state record stale and ask `file_sid()` again; that calls
  `os_recover()` (one thread, the others wait on the record's lock) and the
  request is repeated, at most 3 times. The record is also found stale when the
  client ID was replaced by the lease thread or another file's recovery (the
  client generation changed).
* **Recovery of one file.** `h4_reclaim()`: a new client ID if needed
  (`SETCLIENTID`, with the **same** client-id string as before, which is what
  lets a restarted server match us to the clients it knew), then `OPEN` with
  `CLAIM_PREVIOUS` and the access modes of all opens of the file. A server that
  does not allow it (`NO_GRACE`, `RECLAIM_BAD`, the grace period is over, it
  never knew us) gives `ENOTRECOVERABLE`, and the file is opened by the name it
  was last seen under (`reopen_by_name()`, which checks it got the same file
  handle). If the name is gone or belongs to another file the record goes to
  `anon`: I/O continues with the anonymous stateid, as for a file without open
  state.
* **Unstable writes** need nothing extra: the verifier check of W3 notices the
  restart and resends from the in-memory list with the anonymous stateid.

**Not done.** Recovery is lazy, on the next request of an open file; an idle
file is not reclaimed in the grace period, it is opened by name later. Locks
are not recovered (there is no byte-range locking yet). No `OPEN_DOWNGRADE`.

**Test.** `t0022-nfs4-restart.sh` stops nfsd, sets lease and grace time to 15 s
(`/proc/fs/nfsd/nfsv4leasetime`, `nfsv4gracetime`), starts it, and restarts it
three times with files open: I/O inside the grace period, after it, and on a
file renamed in between. It puts the original times back at the end.


## 14. Files removed while open (silly rename), and the OPEN/CLOSE race

**Silly rename** is the same for NFSv3 and NFSv4 and lives in the FUSE layer
(`fuse/hsx_fuse_silly.c`), not in a protocol: the server would delete a file
that is unlinked or overwritten by `rename` while it is open, and every later
request on it would fail with `ESTALE` (xfstests generic/035).

* The FUSE layer counts the open files of each inode (`i_opens`: `open`,
  `create`, `opendir`; `release`, `releasedir`) and of the whole mount.
* `unlink` and `rename` (over an existing name) look the victim up only when
  some file is open at all. A regular file with `i_opens > 0` is renamed to
  `.nfs<inode, 16 hex><counter, 8 hex>` in its own directory (the counter
  starts from time and pid, so a name left over by a dead daemon is not
  overwritten) and the call succeeds. The inode remembers the hidden name and
  its directory (`silly_name`, `silly_dir`; the directory is kept alive by one
  extra lookup count). If the file is closed meanwhile it is removed at once.
* The last `release` removes the hidden name. The file reports `st_nlink` 0
  until then (`hsfs_generic_fillattr()`, `getattr`).
* A failed `rename` puts the file back under its name.
* A **directory** cannot be kept. `rmdir`, or `rename` over an empty directory,
  of an open directory sets `i_gone`: `getattr` is answered from the cached
  attributes with `st_nlink` 0.
* Only opens by this mount are known, a file open elsewhere is removed as before.

**The OPEN/CLOSE race (NFSv4).** All opens of a file share one stateid on the
server (section 11), and the last CLOSE ends it. An OPEN that the server
executed between our decision to close (last reference gone) and the CLOSE
itself got its stateid killed: every later READ and WRITE of that open failed
with `BAD_STATEID`, recovery tried a reclaim (`NO_GRACE`) and opened by name
again, thousands of times, and in the end gave `EIO` (generic/095, generic/451).
Now an OPEN (up to the record of its result) and a CLOSE (from the last
reference to the reply) exclude each other (`open_lock`). A request that gets
`OLD_STATEID` because another open made the stateid newer after we copied it is
repeated with the newer one, without recovery (`h4_state_old()`).
