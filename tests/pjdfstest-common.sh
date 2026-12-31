# Shared setup for t0016 (pjdfstest, C) and t0017 (pjdfstest, Rust): mount an
# NFSv4 export of a scratch directory with nfs-fuse and leave the mount point in
# $MNT.  Sourced, not run.
#
# These suites take minutes, so they run only when the matching git submodule
# under contrib/ is checked out (git submodule update --init contrib/...);
# otherwise the test is skipped.  Same requirements as t0012 otherwise.

skip() { echo "SKIP: $*"; exit 77; }

# become root if we can (CI runs as an unprivileged user with passwordless sudo)
if [ "$(id -u)" != 0 ] && command -v sudo >/dev/null && sudo -n true 2>/dev/null; then
	exec sudo -n "$0" "$@"
fi

TESTDIR=$(cd "$(dirname "$0")" && pwd)
TOP=$(cd "$TESTDIR/.." && pwd)

# $1: file that exists only when the submodule is checked out
need_submodule() {
	[ -e "$TOP/$1" ] || skip "submodule not checked out ($(dirname "$1")): git submodule update --init"
}

[ "$(id -u)" = 0 ]            || skip "needs root"
[ -c /dev/fuse ]              || skip "no /dev/fuse"
command -v fusermount3 >/dev/null || skip "no fusermount3"
command -v exportfs >/dev/null    || skip "no exportfs (nfs-utils)"
systemctl is-active --quiet nfs-server 2>/dev/null ||
systemctl is-active --quiet nfs-kernel-server 2>/dev/null ||
	skip "no NFS server running (nfs-server / nfs-kernel-server)"
BIN=$TOP/fuse/nfs-fuse
[ -x "$BIN" ] || skip "nfs-fuse is not built"

export LC_ALL=C
WORK=$(mktemp -d)
EXPORT=$WORK/export
MNT=$WORK/mnt
mkdir -p "$EXPORT" "$MNT"
# the suites switch to other users: they must be able to reach the mount point
chmod 755 "$WORK" "$EXPORT" "$MNT"

cleanup() {
	cd /
	fusermount3 -u "$MNT" 2>/dev/null || umount -l "$MNT" 2>/dev/null
	pkill -9 -f "nfs-fuse .*$MNT" 2>/dev/null
	exportfs -u "127.0.0.1:$EXPORT" 2>/dev/null
	rm -rf "$WORK" "$EXTRA_CLEAN"
}
trap cleanup EXIT

# allow_other: other users may enter the mount; default_permissions: the kernel
# checks their access (all requests go to the server with one credential).
mount_nfs4() {
	exportfs -o rw,insecure,no_root_squash,fsid="$1" "127.0.0.1:$EXPORT" || skip "exportfs failed"
	"$BIN" -o nfsvers=${NFS_FUSE_TEST_NFSVERS:-4},allow_other,default_permissions "127.0.0.1:$EXPORT" "$MNT"
	for _ in $(seq 1 50); do mountpoint -q "$MNT" && break; sleep 0.2; done
	mountpoint -q "$MNT" || { echo "not ok - mount failed"; exit 1; }
}
