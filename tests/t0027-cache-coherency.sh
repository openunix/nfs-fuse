#!/bin/bash
# A file changed by another client must not be served from the kernel's cache
# of this one.  Two mounts of the same export stand for two clients; the first
# keeps a file open (an open file keeps its cached data) and the second changes
# the file.
#
# The kernel already drops its data when the size or modification time it is
# told changes (FUSE_CAP_AUTO_INVAL_DATA).  What it cannot see is a write that
# leaves both as they were (the other client puts the time back), and that is
# what the "c" rounds do: NFSv4 sees a new change attribute, NFSv3 a new change
# time, in the next GETATTR.  The "w" round is the plain case, through the
# attributes (wcc data) in the reply to our own write.
#
# Needs root, /dev/fuse, fusermount3, python3 and a running Linux NFS server
# (with mountd v3 for the NFSv3 round); skipped (exit 77) otherwise.

skip() { echo "SKIP: $*"; exit 77; }

if [ "$(id -u)" != 0 ] && command -v sudo >/dev/null && sudo -n true 2>/dev/null; then
	exec sudo -n "$0" "$@"
fi
[ "$(id -u)" = 0 ]            || skip "needs root"
[ -c /dev/fuse ]              || skip "no /dev/fuse"
command -v fusermount3 >/dev/null || skip "no fusermount3"
command -v python3 >/dev/null     || skip "no python3"
command -v exportfs >/dev/null    || skip "no exportfs (nfs-utils)"
systemctl is-active --quiet nfs-server 2>/dev/null ||
systemctl is-active --quiet nfs-kernel-server 2>/dev/null ||
	skip "no NFS server running (nfs-server / nfs-kernel-server)"

BIN=$(cd "$(dirname "$0")/../fuse" && pwd)/nfs-fuse
[ -x "$BIN" ] || skip "nfs-fuse is not built"

export LC_ALL=C
WORK=$(mktemp -d)
EXPORT=$WORK/export
MNT=$WORK/a
MNT2=$WORK/b
mkdir -p "$EXPORT" "$MNT" "$MNT2"
chmod 755 "$WORK"

cleanup() {
	fusermount3 -u "$MNT" 2>/dev/null || umount -l "$MNT" 2>/dev/null
	fusermount3 -u "$MNT2" 2>/dev/null || umount -l "$MNT2" 2>/dev/null
	exportfs -u "127.0.0.1:$EXPORT" 2>/dev/null
	rm -rf "$WORK"
}
trap cleanup EXIT

n=0; failed=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed=1; fi; }

mount_both() {
	local opts=$1 m
	for m in "$MNT" "$MNT2"; do
		"$BIN" -o "$opts,allow_other,default_permissions" "127.0.0.1:$EXPORT" "$m"
		for _ in $(seq 1 50); do mountpoint -q "$m" && break; sleep 0.2; done
		mountpoint -q "$m" || return 1
	done
}
umount_both() {
	fusermount3 -u "$MNT"; fusermount3 -u "$MNT2"
	for _ in $(seq 1 25); do mountpoint -q "$MNT" || mountpoint -q "$MNT2" || return 0; sleep 0.2; done
}

# Keep $A/f open and read, let the other client change it, do $3, read again
# through the same open file; print what that read returned.
#   w: write one byte ourselves (the reply to it carries the wcc data)
#   c: same size and modification time as before, wait, stat (a GETATTR)
#      (the time is put back with utime; the change time moves anyway)
holder() {
	python3 -I - "$1" "$2" "$3" <<'P'
import os, subprocess, sys, time
a, b, how = sys.argv[1:4]
fd = os.open(a + "/f", os.O_RDWR)
assert os.pread(fd, 8, 0) == b"AAAAAAAA"        # now in the kernel's cache
ref = os.stat(b + "/f")
subprocess.check_call(["sh", "-c", "printf BBBBBBBB | dd of='%s/f' conv=notrunc 2>/dev/null" % b])
if how == "c":
    os.utime(b + "/f", ns=(ref.st_atime_ns, ref.st_mtime_ns))
    time.sleep(5)                               # the attributes time out
    os.stat(a + "/f")                           # the change is noticed here...
    time.sleep(1)                               # ...and the notification is sent
else:
    os.pwrite(fd, b"x", 100)
    time.sleep(1)                               # the notification is sent
print(os.pread(fd, 8, 0).decode())
P
}

round() {
	local v=$1 fsid=$2 how=$3 opts got
	echo "# NFSv$v ($how)"
	if [ "$v" = 3 ]; then
		command -v rpcinfo >/dev/null && rpcinfo -t 127.0.0.1 mountd 3 >/dev/null 2>&1 || { echo "ok - (skipped NFSv3: no mountd v3)"; return; }
	fi
	command rm -rf "$EXPORT"; mkdir -p "$EXPORT"
	head -c 200 /dev/zero | tr '\0' A > "$EXPORT/f"
	exportfs -o rw,insecure,no_root_squash,fsid="$fsid" "127.0.0.1:$EXPORT" || skip "exportfs failed"
	# (the kernel keeps attributes for 3 s by default: the test is faster,
	# or sleeps longer)
	opts="nfsvers=$v"
	mount_both "$opts"; ok $? "v$v/$how: both mounted"
	got=$(holder "$MNT" "$MNT2" "$how")
	[ "$got" = BBBBBBBB ]; ok $? "v$v/$how: the open file shows the change of the other client (got '$got')"
	umount_both; ok $? "v$v/$how: unmounted"
}

round 3 91 w
round 3 93 c
round 4 92 c
exit $failed
