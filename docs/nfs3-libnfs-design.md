# NFSv3 on libnfs: replacing the libtirpc client

Status: **implemented** in one change (steps 2 to 5 of section 10, with the
transport inside `nfs3/hsfs_nfs3_rpc.c`: one generic `hsi_nfs3_call()` that copies
the reply out by encoding it again into memory owned by the caller, instead of
one `h3_*` function per procedure). Author: Claude, for
review by the maintainers. Related: [design.md](design.md) section 8,
[nfs4-design.md](nfs4-design.md) sections 9 and 10, issues #17 (global RPC
lock), #37 (NFSv4.1/4.2), #9 (mount options), #29 (pjdfstest over NFSv3).

Contents

1. [Why](#1-why)
2. [Goals and non-goals](#2-goals-and-non-goals)
3. [What there is today](#3-what-there-is-today)
4. [What libnfs offers](#4-what-libnfs-offers)
5. [Design](#5-design)
6. [Operation mapping](#6-operation-mapping)
7. [Behaviour that must not change](#7-behaviour-that-must-not-change)
8. [Build and licensing](#8-build-and-licensing)
9. [Test plan](#9-test-plan)
10. [Plan in steps](#10-plan-in-steps)
10a. [What the NFSv4 port taught us](#10a-what-the-nfsv4-port-taught-us)
11. [Risks and open questions](#11-risks-and-open-questions)
12. [Alternatives considered](#12-alternatives-considered)

---

## 1. Why

NFSv4 already goes through libnfs (as a COMPOUND transport only). NFSv3 still
has its own client on libtirpc. Having both costs:

* **Two RPC stacks.** Connection handling, timeouts, reconnect and retry exist
  twice (`hsi_nfs3_clnt_call()` and `compound_ex()`), with different bugs. The
  next big feature (NFSv4.1/4.2, #37) will need a transport that libnfs
  already has; a tirpc NFSv3 next to it only adds code.
* **IPv4 only.** `clnt_addr_t` holds a `struct sockaddr_in`; the NFSv4 path
  (libnfs) has no such limit.
* **Generated code and a licence question.** `nfs3/nfs3.x`, `mount.x` and
  `acl3.x` are hand-kept copies of the protocol definitions, compiled with
  `rpcgen` into about 1900 lines of XDR code at every build. Their licensing
  is the one open item of the GPLv3 re-licensing (`docs/licensing.md`). With
  libnfs the types come from the installed headers and these files go away.
* **Dependencies.** libtirpc and `rpcgen` are build requirements only because
  of NFSv3 (and `rpc/auth_gss.h` for an include that nothing uses).
* **A global shape that suits neither.** One `CLIENT` per mount serialises
  calls inside tirpc; NFSv4 serialises them in `rpc_lock`. Issue #17 wants
  this fixed once, in one transport, not twice.

## 2. Goals and non-goals

Goals

* NFSv3 (and the MOUNT protocol, portmap and, where possible, NFS_ACL) through
  libnfs's public API only. No private libnfs structures (the lesson of
  README.libnfs).
* The same libnfs versions as NFSv4: 5.0.2 and later, including master.
* The same structure as the NFSv4 client (wire layer `h3_*` plus the existing
  operation files, same helpers), so that the two stay maintainable together
  and #17 / NFSv4.1 can later be done once, in a shared transport.
* No change visible to users: mount options, behaviour, errors, ACLs.
* Remove libtirpc, `rpcgen` and the three `.x` files.

Non-goals (separate work, but the design must not make them harder)

* `UNSTABLE` writes and `COMMIT` for NFSv3 (today every write is `FILE_SYNC`).
* NLM locking, Kerberos, per-caller credentials.
* Several mounts per process.

## 3. What there is today

`nfs3/` is about 7800 lines, of which 1430 + 294 + 209 are generated-XDR
sources checked in next to their `.x` files (and regenerated at build time).

| Piece | Where | tirpc use |
|---|---|---|
| Mount: parse options, portmap lookup, MOUNT v3 `MNT`/`UMNT`, root file handle | `hsi_nfs3_mount.c` (852 lines) | `clnttcp_create`, `clntudp_bufcreate`, `clnt_call`, `pmap_getport`, `authunix_create_default` |
| One file per NFS procedure (`hsi_nfs3_getattr.c` ...) | 24 files | each builds args, calls `hsi_nfs3_clnt_call()`, frees with `clnt_freeres()` |
| NFS_ACL (Solaris side protocol, program 100227) | `hsi_acl3.c`, `acl3.x` | second `CLIENT` (`sb->acl_clntp`) |
| Retry and reconnect | `hsi_nfs3_clnt_call()` | retries `EAGAIN` five times, reconnects on `ENOTCONN`/`ECONNRESET` by recreating the `CLIENT` from a saved `clnt_addr_t` |
| Types | generated `include/nfs3.h`, `mount.h`, `acl3.h` | `fattr3`, `nfs_fh3`, `*3args`, `*3res` used all over `nfs3/` and in `include/hsfs_nfs.h` |
| Options, fstab | `fstab.c`, `nfs_mntent.c`, option parser in `hsi_nfs3_mount.c` | none (stay as they are) |

Credentials: the `CLIENT` uses `authunix_create_default()`, i.e. the uid, gid
and groups of the daemon, for every request (permissions are decided from
`hsfs_inode` data in the FUSE layer, see design.md section 10).

## 4. What libnfs offers

Checked against the installed 5.0.3 headers and the libnfs master source
(84449f8). Items marked **(verify)** have not been tried yet and are the first
thing step 1 of the plan checks.

| Need | libnfs call | 5.0.x | master |
|---|---|---|---|
| NFSv3 procedures on file handles | `rpc_nfs3_<proc>_async()` (5.0.x), `rpc_nfs3_<proc>_task()` (master; the `_async` names are gone) | yes | yes |
| READ into a buffer | `rpc_nfs3_read_async(rpc, cb, args, priv)` returns the data in the result (copy); master `rpc_nfs3_read_task()` / `readv_task()` receive into the caller's buffer | copy | zero copy |
| WRITE | `rpc_nfs3_write_async(rpc, cb, args, buf)` | yes | yes (`writev_task`) |
| READDIRPLUS, FSINFO, PATHCONF, ACCESS, COMMIT, MKNOD, LINK ... | one call each | yes | yes |
| MOUNT v3 (`MNT`, `UMNT`) | `rpc_mount3_mnt_async()`, `rpc_mount3_umnt_async()` | yes | yes |
| portmap v2 `GETPORT` | `rpc_pmap2_getport_async()`, or `rpc_connect_program_async()` which does it | yes | yes |
| Connect to a fixed port, tell libnfs the program | `rpc_connect_port_async(rpc, host, port, program, version, ...)` | yes | yes (needed since master, see below) |
| AUTH_SYS identity | `rpc_set_uid()`, `rpc_set_gid()`, `rpc_set_auth()` | yes | yes |
| Own event loop | `rpc_get_fd()`, `rpc_which_events()`, `rpc_service()`, `rpc_set_timeout()` | yes | yes |
| UDP | `rpc_init_udp_context()` | yes **(verify: v3 over UDP)** | yes |
| NFS_ACL (`GETACL`, `SETACL`) | `rpc_nfsacl3_getacl_task()` ... | **no** | yes |

Consequences

1. **Two call spellings** (`_async` against `_task`), exactly as for NFSv4's
   `rpc_nfs4_compound_async2` / `_task2`. The same answer applies: `configure`
   checks one symbol (`rpc_nfs3_getattr_task`) and a small macro set maps one
   name to the other (section 5.4).
2. **NFS_ACL needs master.** In 5.0.x there is no NFSACL client in the public
   API; decided: disabled with 5.0.x, see section 5.7.
3. **The program and version must be told to libnfs** when connecting
   (`rpc_connect_port_async` / `rpc_connect_program_async`), otherwise master
   misreads error replies to a READ (we hit this for NFSv4 in PR #42). Plain
   `rpc_connect_async` is not enough.
4. Replies are XDR structures owned by libnfs and valid only inside the
   callback. The call wrapper copies out what the caller wants there (the same
   `handler` pattern as `compound_ex()`), so there is no `clnt_freeres()`.

## 5. Design

### 5.1 The same layering as NFSv4

NFSv4 has two layers and NFSv3 gets the same two (see nfs4-design.md,
sections 1 and 10):

| | NFSv4 (done) | NFSv3 (this design) |
|---|---|---|
| Wire layer | `nfs4/hsi_nfs4_rpc.c/.h`: `h4_*` functions, one per operation, taking plain C arguments (file handle bytes, offsets, buffers) and returning decoded results (`struct h4_attr`, ...). Knows libnfs, nothing of `hsfs_inode`. | `nfs3/hsfs_nfs3_rpc.c, include/hsfs_nfs3_rpc.h`: `h3_*` functions, one per procedure, same style (`h3_getattr()`, `h3_lookup()`, `h3_read()` ...). Knows libnfs, nothing of `hsfs_inode`. |
| Operation layer | `nfs4/hsi_nfs4.c`: the `hsfs_nfs_ops` table entries, inode handling, attribute conversion. | the existing `nfs3/hsi_nfs3_<op>.c` files, unchanged in name, signature and table (`hsi_nfs3_ops`); each calls one `h3_*` function instead of `clnt_call()`. |
| Mount | `h4_mount()` (connect, root file handle) + `hsi_nfs4_mount()` | `h3_mount()` (portmap, MOUNT, connect) + `hsi_nfs3_mount()` keeps option parsing, retry loop, `fill_super` |
| Transport helpers | `sync_call`, `wait_for_reply()`, `connect_once()`, `reconnect()`, `queue_compound()` shim, `rpc_lock` | the same helpers, with the same behaviour, in `hsfs_nfs3_rpc.c`: `queue_call()` shim, `wait_for_reply()`, `connect_once()`, `reconnect()`, `rpc_lock` |
| Libnfs access | public API only, `pkg-config libnfs`, `<nfsc/...>` headers | the same |
| Sync over async | a call queues one PDU, then `poll()` + `rpc_service()` under `rpc_lock` until the callback ran; the handler decodes inside the callback | identical; `h3_*` pass a `handler` that copies the result out inside the callback |

The point of this symmetry: whoever knows one protocol's wire layer can read
the other, a fix in one (like the dead-connection handling of PR #42) is
mirrored in the other in the same shape, and the FUSE layer and the dispatch
table do not change at all.

**Shared code.** The helpers are first *copied*, not extracted: it keeps the
NFSv4 code untouched and the first pull request small and reviewable. Once both
exist and pass, a later cleanup moves the common part (about 250 lines) to
`nfs_common/hsi_rpc.c`; that is also the natural place for the service thread
of issue #17 (section 5.2). The copy is deliberate and short-lived; section 10
has it as a step of its own.

Handler pattern, as in `h_read`/`h_write` of NFSv4:

```c
struct getattr_out { struct h3_attr *attr; };

static int h_getattr(void *res, void *priv)		/* inside the callback */
{
	GETATTR3res *r = res;

	if (r->status != NFS3_OK)
		return status_to_errno(r->status);
	return copy_fattr(&r->GETATTR3res_u.resok.obj_attributes, priv);
}

int h3_getattr(const uint8_t *fh, uint32_t fhlen, struct h3_attr *out)
{
	GETATTR3args a = { .object = { fhlen, (char *)fh } };

	return call(NFS3_GETATTR, &a, h_getattr, out);
}
```

`call()` is the NFSv3 `compound_ex()`: queue, wait, reconnect and resend,
retry `JUKEBOX` (the NFSv3 `DELAY`), return an errno.

### 5.2 Concurrency

As NFSv4 today: one connection per program, one request in flight, `rpc_lock`.
That is not worse than tirpc (a TCP `CLIENT` serialises calls too), and it keeps
both protocols on the same footing for issue #17. The fix for #17 (a service
thread owning `rpc_service()`, calls waiting on a per-call condition variable,
several requests in flight on one connection) is designed once for both
protocols after the NFSv3 port, in `nfs_common/hsi_rpc.c`.

### 5.3 Types

NFSv3 code uses the rpcgen types (`nfs_fh3`, `fattr3`, `getattr3res`,
`write3args` ...), and so do `include/hsfs_nfs.h` and the inode code. libnfs
ships XDR types of the same protocol, with mostly the same field names
(`fattr3`, `nfs_fh3`, `GETATTR3res`, `WRITE3args`). Differences are in
spelling (upper-case struct tags `GETATTR3res`, `READ3resok`), in the file
handle (`struct nfs_fh3 { u_int data_len; char *data_val; }` against the
generated `{ u_int data_len; char *data_val; }`), and in the nested `post_op_attr`
unions.

Decision (as for NFSv4, where everything is compiled against the installed
`<nfsc/libnfs-raw-nfs4.h>`): use the libnfs headers' types in the wire layer
and delete the generated ones. Only `h3_*` see the XDR types; the operation
files get plain structures (`struct h3_attr`, `fh` bytes), so the spelling
differences stay in one file. Where `include/hsfs_nfs.h` and `nfs_common/` use `nfs_fh3`
they use the libnfs one (same layout, verified by a `_Static_assert` in
`hsi_nfs3.h` on `sizeof` and the member offsets). A compile-time rename table
in `hsi_nfs3.h` covers the 20 or so spelling differences, so that the
24 operation files change only in the call and in freeing, not in how they read
the result.

### 5.4 The `_async`/`_task` shim

```c
/* hsi_nfs3.h */
#ifdef HAVE_RPC_NFS3_TASK
# define NFS3_QUEUE(proc) rpc_nfs3_##proc##_task
#else
# define NFS3_QUEUE(proc) rpc_nfs3_##proc##_async
#endif
```

The two spellings differ only in the name and in the return value
(`int`, 0 on success, against `struct rpc_pdu *`, NULL on failure); the shim
normalises that to `0` / `-1`. READ and WRITE are the only calls that need
more: with master the read goes through `rpc_nfs3_read_task()` into the
caller's buffer (as `h_read` does now for NFSv4), with 5.0.x the data comes
back in the result and is copied once. WRITE passes the buffer in both.

### 5.5 Mount

`hsi_nfs3_mount()` keeps its structure (retry loop with `retry=` minutes,
`bg`/`fg`, `hsfs_opts`) and replaces only the calls:

1. Resolve the server (`getaddrinfo`, IPv4 and IPv6; this alone removes the
   IPv4 limit).
2. Ports: `port=`/`mountport=` if given, else
   `rpc_pmap2_getport_async()` for MOUNT (100005 v3) and NFS (100003 v3), as
   today. With `proto=tcp` (default).
3. `rpc_mount3_mnt_async()` for the export path; take the root file handle and
   the list of flavours (still only AUTH_SYS is used; `sec=` other than `sys`
   keeps today's warning).
4. Connect the NFS connection (and, if the server answers `NULL` on program
   100227, the ACL one), run the `NULL` procedure as the "ping" the code does
   now.
5. Unmount: `rpc_mount3_umnt_async()`, best effort, as today.

`h3_mount()` does steps 2 to 5 in the wire layer, exactly where `h4_mount()`
sits for NFSv4 and with the same `connect_once()`. The `mount_data` parsing,
`fstab.c` and `nfs_mntent.c` are untouched.

### 5.6 Credentials, timeouts, retry

* Identity: `rpc_set_uid(getuid())`, `rpc_set_gid(getgid())` (libnfs builds
  AUTH_SYS from them); supplementary groups are what libnfs sends by default.
  **(verify)** that this equals what `authunix_create_default()` sends
  (uid, gid and the group list); if the group list differs, `rpc_set_auth()`
  with a hand-built `AUTH` keeps today's behaviour.
* Timeouts: `timeo` (tenths of a second) and `retrans` map to
  `rpc_set_timeout()` (per request, ms) and the number of resends in
  `call()`. The current "retry `EAGAIN` 5 times, one second apart" is
  kept for `NFS3ERR_JUKEBOX` (`EJUKEBOX`), which is what produces it today.
* Reconnect: as in NFSv4 (`reconnect()` is the same code as NFSv4's), including
  the case found in PR #42 where master reports a dead connection through the
  callback instead of from `rpc_service()`.
* Non-idempotent calls (`CREATE`, `MKDIR`, `REMOVE`, `RENAME`, `LINK`,
  `SYMLINK`, `MKNOD`, `SETATTR` with guard) resent after a reconnect may fail
  with `EEXIST`/`ENOENT` if the first attempt did succeed and the server's
  duplicate-request cache missed. tirpc has the same problem; **(verify)** that
  libnfs resends with the original xid (it requeues the PDU), which lets the
  server's cache answer. Document either way.

### 5.7 NFS_ACL

**Decision (maintainer): NFS_ACL is available only when libnfs has it.** Built
with libnfs master (which has `rpc_nfsacl3_getacl_task()` and friends),
`configure` defines `HAVE_RPC_NFSACL3` and ACLs work as today through
`getxattr`/`setxattr` of `system.posix_acl_access` and `system.posix_acl_default`.
Built with a 5.0.x libnfs (the distribution's), NFS_ACL is **disabled**:

* no second connection to program 100227 is made at mount (no
  "Not supported ACL" probing);
* `getxattr`/`setxattr` of the ACL names return `ENOTSUP`, as for a server
  without NFS_ACL today; other xattr names are unaffected;
* the man page (limitations) and NEWS say that NFSv3 ACLs need a libnfs with
  NFS_ACL support, and `nfs-fuse --version` (or the debug log at mount) says
  whether it was built in.

The CI source job (master) tests ACLs, the distro job tests that they are
cleanly refused. No private NFS_ACL client is written. The previously
considered alternatives (hand-written client, dropping ACLs everywhere) are
rejected.

### 5.8 UDP

**Decision (maintainer): agreed.** `proto=udp` works today (tirpc
`clntudp_bufcreate`). libnfs has a UDP context, but UDP with the connect calls
and master's read path is untested, and NFSv3 over UDP is deprecated (the Linux
server disables it by default). The spike (step 1) tries it with the wire
layer: if it works, `proto=udp` stays; if not, it is refused at mount with a
clear message (`proto=udp is not supported`) and the man page and NEWS say so.

## 6. Operation mapping

Each `hsi_nfs3_<op>.c` keeps its name, its signature and its place in the
dispatch table; "fill XDR args, `clnt_call()`, `clnt_freeres()`" becomes
"call one `h3_*` function" (example in 5.1). The XDR arguments and the result
conversion move into `hsfs_nfs3_rpc.c`.

| NFS procedure | libnfs call | Notes |
|---|---|---|
| GETATTR, SETATTR, LOOKUP, ACCESS, READLINK | `rpc_nfs3_<name>` | straight |
| READ | `read` (copy) / `read_task` into buffer | zero copy only on master, same wrapper |
| WRITE | `write` / `writev_task` | still `FILE_SYNC` |
| CREATE, MKDIR, SYMLINK, MKNOD, REMOVE, RMDIR, RENAME, LINK | one call each | new-object `post_op_fh3` and attributes copied in the callback |
| READDIR, READDIRPLUS | `readdir`, `readdirplus` | the entry list is a linked list owned by libnfs: the handler converts it to `struct h3_dirent`s inside the callback (the NFSv4 readdir does the same) |
| FSSTAT, FSINFO, PATHCONF | `fsstat`, `fsinfo`, `pathconf` | straight |
| COMMIT | `commit` | unused today; available for the later `UNSTABLE` work |
| NFS_ACL GETACL, SETACL | `rpc_nfsacl3_*` | section 5.7 |
| MOUNT MNT, UMNT; portmap GETPORT | `rpc_mount3_*`, `rpc_pmap2_getport_*` | section 5.5 |

## 7. Behaviour that must not change

* Mount options and their parsing, the `bg`/`fg`/`retry` loop, error messages
  at mount.
* Errno mapping (`hsi_nfs3_stat_to_errno()`), including `EJUKEBOX` -> retry.
* The attribute handling in the inode layer (`nfs_refresh_inode()`), the
  `FILE_SYNC` write, directory cookie handling, the lookup of `.` added for
  file handles (PR #38).
* The test hook `HSFS_NFS3_TEST` programs in a few operation files link
  against tirpc; they are standalone developer tools that nothing builds in
  `make check`. They are deleted with the port (no test depends on them); agreed by the maintainer.

## 8. Build and licensing

* `configure.ac`: drop `AC_CHECK_LIB([tirpc])`, `TIRPC_HEADERS`,
  `--with-tirpc-headers`, `AC_PATH_PROG([RPCGEN])` and the `auth_gss.h`
  workaround. Add `AC_CHECK_LIB([nfs],[rpc_nfs3_getattr_task])` ->
  `HAVE_RPC_NFS3_TASK` (else check `rpc_nfs3_getattr_async`), and
  `rpc_nfsacl3_getacl_task` -> `HAVE_RPC_NFSACL3`.
* `nfs3/Makefile.am`: remove the `.x` rules and generated sources;
  `include/nfs3.h`, `mount.h`, `acl3.h` are no longer generated.
* Delete `nfs3/nfs3.x`, `mount.x`, `acl3.x` and the generated `*.xdr`, `*xdr.c`.
  This closes the open licensing item on those three files (nothing of them
  remains), so `docs/licensing.md` and `REUSE.toml` lose their rows.
* CI: the Ubuntu image no longer needs `libtirpc-dev` and `rpcgen`.
  `README`, `docs/design.md` (sections 2, 8, 13) and the man page lose the
  tirpc mentions.

Net size: about 2200 lines of generated or private XDR and `CLIENT` plumbing
leave; about 400 lines of shared transport and shims come (most of them moved
from `nfs4/hsi_nfs4_rpc.c`).

## 9. Test plan

Existing, run for every step on libnfs 5.0.2, 5.0.3 and master:

* `t0021-nfs3-basic`, `t0024-silly-rename` (the NFSv3 half),
  `t0010`/`t0011`/`t0018` (command line, mount helper),
* the NFSv4 tests unchanged after step 1 (shared transport),
* xfstests with `NFS_FUSE_TEST_NFSVERS=3` (the `t0023` curated list, then
  `-g quick` against `tests/xfstests.expected-failures`),
* pjdfstest over NFSv3 (#29) becomes the main regression suite for this port.

New:

* `t0026-nfs3-reconnect`: restart `nfs-server` under a mounted NFSv3 file
  system, then read, write, create; with a non-idempotent op in flight if it
  can be timed (the NFSv3 counterpart of `t0022`).
* ACL test (`getfacl`/`setfacl` round trip) in `t0021` with `HAVE_RPC_NFSACL3`;
  without it the same test checks that the ACL xattrs give `ENOTSUP`.
* IPv6 mount (`[::1]:/export`) if the host's `nfsd` listens on it.
* Large and unaligned reads and writes (1 byte, `rsize`+1, 1 MiB) against a
  checksum, the case that caught the NFSv4 zero-copy problems.
* A timing check (dd 1 GiB read and write, `fio` 4K random) before and after;
  the port must not be slower than tirpc by more than noise.

## 10. Plan in steps

Each step is one pull request that keeps `make check` green on libnfs 5.0.2,
5.0.3 and master (the CI matrix of the NFSv4 work: distro job and source job),
with the documents updated in the same pull request, as for the libnfs
decoupling (PR #39).

1. **Spike (no merge).** Verify the "(verify)" items: UDP, the AUTH_SYS group
   list, xid on resend, portmap + `rpc_connect_port_async` with the MOUNT
   program, `rpc_mount3_mnt_async` on 5.0.2. Output: a short note in this
   document and the answer on UDP (5.8).
2. **Wire layer skeleton and mount.** `nfs3/hsfs_nfs3_rpc.c, include/hsfs_nfs3_rpc.h` with the
   helpers (copied from NFSv4), `h3_mount()`, `h3_null()`; `hsi_nfs3_mount()`
   uses them for MOUNT and the ping, operations still on tirpc for this one
   step (both in the binary).
3. **The operations**, in groups, each operation file turning into
   "arguments, one `h3_*` call, convert": attributes and lookup (getattr,
   setattr, lookup, access, readlink, statfs/fsinfo/pathconf); namespace
   (create, mkdir, mknod, symlink, link, unlink, rmdir, rename); data and
   directories (read, write, readdir, readdirplus). The `NFS3_QUEUE` shim
   lands with the first group.
4. **NFS_ACL** (5.7: only with libnfs that has it, disabled otherwise).
5. **Remove tirpc**: `.x` files, `rpcgen`, configure and Makefile changes,
   CI packages, `REUSE.toml`, documents, NEWS.
6. **Share the transport** (cleanup): move the helpers now present in both
   wire layers to `nfs_common/hsi_rpc.c`.
7. *(own design)* service thread and several requests in flight (#17); then
   `UNSTABLE` + `COMMIT` for NFSv3.

Rough size: step 2 about 500 lines, step 3 about 2500 (mostly mechanical),
step 4 about 250, step 5 mostly deletions, step 6 net minus 250.

## 10a. What the NFSv4 port taught us

These cost debugging time there; the NFSv3 wire layer starts with them done.

* Connect with `rpc_connect_port_async(rpc, host, port, program, version, ...)`,
  not `rpc_connect_async()`: master reads error replies of a READ as data and
  drops the connection otherwise.
* A dead connection arrives as a callback with `RPC_STATUS_ERROR` (master) or as
  an error from `rpc_service()` (5.0.x); handle both, reconnect and resend.
* Keep `auto_reconnect` off and the retry policy in our wrapper.
* The reply is valid only in the callback; copy there.
* For READ, master wants the destination buffer when the request is queued;
  5.0.x returns the data in the reply. Hide it in the wrapper (a thread-local
  destination, as `read_dest` does for NFSv4).
* `libnfs` has no `RPC` lock of its own for our use: take `rpc_lock` around
  queue + wait, and never run two tests that restart `nfsd` at once.
* Test against 5.0.2 (the distribution's), 5.0.3 and master, always.

## 11. Risks and open questions

* **Behaviour difference in retry/reconnect.** tirpc and libnfs differ in what
  they do on a broken connection and on slow servers. Mitigation: the
  reconnect test, and keeping the retry policy in our wrapper, not in libnfs
  (`auto_reconnect` stays off, as for NFSv4).
* **libnfs master moves.** Its API already changed between 5.0 and 8.x (the
  `_task` rename, READ/WRITE). The CI source job against master catches the
  next change early, as it did here; the shim in one header limits the repair.
* **Memory ownership.** Results are valid only inside the callback; every
  operation must copy there. A missed copy is a use-after-free. Mitigation:
  handler functions are small and tested with the existing suites under
  AddressSanitizer for one CI run (`--enable-asan`, to be added).
* **Type differences** (section 5.3) could hide layout assumptions; the
  `_Static_assert`s make them compile errors rather than data corruption.
* **ACL without master** (5.7): a user-visible loss on distribution libnfs;
  accepted by the maintainer, documented.
* **UDP** (5.8): kept only if the spike shows it working, agreed.
* **The NFSv3 `HSFS_NFS3_TEST` developer programs** are removed with the port
  (agreed).

## 12. Alternatives considered

* **Keep tirpc.** Zero risk, but keeps two stacks, IPv4-only, `rpcgen`, the
  licence question on the `.x` files, and does nothing for #17 and #37.
* **libnfs's high-level `nfs_*` API (`nfs_mount()`, `nfs_getattr_async()` ...)
  for NFSv3.** Path based and it keeps its own file-handle cache; our inode
  layer needs file-handle based calls and its own cache. The raw
  `rpc_nfs3_*` calls are the right level. (`nfs_mount()` for v3 would also
  hide the MOUNT/portmap steps that the `mountport=` option controls.)
* **Rewrite the XDR by hand** to stay independent of libnfs's types. More code
  than it saves, and libnfs's types are what the shipped library uses.
* **Use the Linux kernel client** (`mount -t nfs`) for NFSv3. Not what this
  project is.
