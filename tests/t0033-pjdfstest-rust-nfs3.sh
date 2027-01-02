#!/bin/bash
# The Rust pjdfstest on an NFSv3 mount (t0017 with NFS_FUSE_TEST_NFSVERS=3).
export NFS_FUSE_TEST_NFSVERS=3
exec "$(dirname "$0")/t0017-pjdfstest-rust.sh" "$@"
