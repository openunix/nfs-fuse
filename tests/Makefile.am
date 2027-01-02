TESTS = t0010-cmdline-dry-run.sh t0011-fake-debug-mount.sh \
	t0012-nfs4-readonly.sh t0013-nfs4-tree-compare.sh t0014-nfs4-namespace.sh \
	t0015-nfs4-write.sh \
	t0016-pjdfstest-c.sh t0017-pjdfstest-rust.sh \
	t0018-mount-helper.sh t0019-install.sh \
	t0020-nfs4-unstable.sh \
	t0021-nfs3-basic.sh \
	t0022-nfs4-restart.sh \
	t0023-xfstests.sh \
	t0024-silly-rename.sh \
	t0025-nfs4-open-race.sh \
	t0026-nfs3-acl-libnfs.sh \
	t0027-cache-coherency.sh \
	t0028-mount-options.sh \
	t0029-nfs3-unstable.sh \
	t0030-nfs3-restart.sh \
	t0031-nfs3-gaps.sh \
	t0032-pjdfstest-c-nfs3.sh \
	t0033-pjdfstest-rust-nfs3.sh

# A test that hangs (a stuck mount, a dead server) must fail, with its log,
# instead of blocking "make check" forever.
TEST_EXTENSIONS = .sh
# 900 s: t0016, t0017 and t0023 run whole test suites (several minutes).
SH_LOG_COMPILER = timeout 900 bash

EXTRA_DIST = $(TESTS) pjdfstest-common.sh xfstests.expected-failures