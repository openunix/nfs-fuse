#!/bin/bash
# The C pjdfstest on an NFSv3 mount (t0016 with NFS_FUSE_TEST_NFSVERS=3).
export NFS_FUSE_TEST_NFSVERS=3
exec "$(dirname "$0")/t0016-pjdfstest-c.sh" "$@"
