# contrib

Third-party test suites, as git submodules (not built by `make`).

| Directory | Upstream | Notes |
|---|---|---|
| `pjdfstest-c` | https://github.com/pjd/pjdfstest | C helper + shell/`prove` tests |
| `pjdfstest-rust` | https://github.com/saidsay-so/pjdfstest | Rust rewrite, in its `rust/` directory |
| `libnfs` | https://github.com/sahlberg/libnfs.git (tag `libnfs-8.1.0`) | Not a test suite: the libnfs for `./configure --with-internal-libnfs`, used by `tests/t0026-nfs3-acl-libnfs.sh` to test NFSv3 ACLs, which the distribution's libnfs 5.0.x cannot do |
| `xfstests` | https://github.com/kdave/xfstests.git | Filesystem regression suite (`./check`); run by `tests/t0023-xfstests.sh`; results in issue #33 |

Fetch with `git submodule update --init contrib/pjdfstest-c contrib/pjdfstest-rust contrib/xfstests contrib/libnfs`.

## Running them on an NFSv4 mount

Mount with `-o nfsvers=4,allow_other,default_permissions` as root: without
`allow_other` other users cannot enter the mount, and without
`default_permissions` nothing checks their access (requests go to the server
with one credential). Mount at a short path that every user can reach, for
example `/mnt/pjd`; the Rust runner uses absolute paths and the socket tests
need paths under 108 bytes.

C (run from a directory inside the mount, as root):

    cd contrib/pjdfstest-c && autoreconf -ifs && ./configure && make
    cd /mnt/pjd/work && prove -r /path/to/nfs-fuse/contrib/pjdfstest-c/tests

Rust (needs `cargo` and the `libacl` development package; the config needs two
existing user/group pairs, e.g. `nobody` and `daemon`, under `[dummy_auth]`):

    cd contrib/pjdfstest-rust/rust && cargo build --release
    ./target/release/pjdfstest -c conf.toml -p /mnt/pjd/rs

Last result (RHEL 9, `nfsd` backend, XFS): C 8796 of 8798 pass (the two
failures are `symlink/03`, a 4095-byte symlink target that XFS rejects); Rust
383 passed, 0 failed, 14 skipped (they need a read-only remount).
