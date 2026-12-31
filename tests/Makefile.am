TESTS = t0010-cmdline-dry-run.sh t0011-fake-debug-mount.sh \
	t0012-nfs4-readonly.sh t0013-nfs4-tree-compare.sh t0014-nfs4-namespace.sh \
	t0015-nfs4-write.sh

# A test that hangs (a stuck mount, a dead server) must fail, with its log,
# instead of blocking "make check" forever.
TEST_EXTENSIONS = .sh
SH_LOG_COMPILER = timeout 240 bash

EXTRA_DIST = $(TESTS)