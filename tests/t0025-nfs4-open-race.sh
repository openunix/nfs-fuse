#!/bin/bash
# NFSv4: many processes open and close one file while another keeps it open
# and reads and writes it.  All opens of a file share one stateid on the
# server, so an OPEN racing with the CLOSE of the last other open used to kill
# the stateid under the long-lived handle: BAD_STATEID / OLD_STATEID, a flood
# of recoveries and, in the end, EIO (xfstests generic/095 and generic/451).
#
# Needs root, /dev/fuse, fusermount3, python3 and a running Linux NFS server;
# skipped (exit 77) otherwise.

skip() { echo "SKIP: $*"; exit 77; }

if [ "$(id -u)" != 0 ] && command -v sudo >/dev/null && sudo -n true 2>/dev/null; then
	exec sudo -n "$0" "$@"
fi
[ "$(id -u)" = 0 ]            || skip "needs root"
[ -c /dev/fuse ]              || skip "no /dev/fuse"
command -v fusermount3 >/dev/null || skip "no fusermount3"
command -v exportfs >/dev/null    || skip "no exportfs (nfs-utils)"
command -v python3 >/dev/null     || skip "no python3"
systemctl is-active --quiet nfs-server 2>/dev/null ||
systemctl is-active --quiet nfs-kernel-server 2>/dev/null ||
	skip "no NFS server running (nfs-server / nfs-kernel-server)"

BIN=$(cd "$(dirname "$0")/../fuse" && pwd)/nfs-fuse
[ -x "$BIN" ] || skip "nfs-fuse is not built"

export LC_ALL=C
WORK=$(mktemp -d)
EXPORT=$WORK/export
MNT=$WORK/mnt
mkdir -p "$EXPORT" "$MNT"
chmod 755 "$WORK"

cleanup() {
	touch "$WORK/stop"
	wait 2>/dev/null
	fusermount3 -u "$MNT" 2>/dev/null || umount -l "$MNT" 2>/dev/null
	exportfs -u "127.0.0.1:$EXPORT" 2>/dev/null
	rm -rf "$WORK"
}
trap cleanup EXIT

exportfs -o rw,insecure,no_root_squash,fsid=88 "127.0.0.1:$EXPORT" || skip "exportfs failed"
"$BIN" -o nfsvers=4 "127.0.0.1:$EXPORT" "$MNT"
for _ in $(seq 1 50); do mountpoint -q "$MNT" && break; sleep 0.2; done

n=0; failed=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed=1; fi; }
mountpoint -q "$MNT"; ok $? "mounted"

F=$MNT/shared
head -c 655360 /dev/zero > "$F"

# the churn: open, read, close, again and again
for i in 1 2 3 4; do
	( while [ ! -e "$WORK/stop" ]; do head -c 65536 "$F" >/dev/null 2>&1; done ) &
done

# the long-lived handle, written and read all the time for 15 s
python3 - "$F" <<'P'
import os, sys, time
fd = os.open(sys.argv[1], os.O_RDWR)
buf = b"x" * 65536
end = time.time() + 15
n = 0
while time.time() < end:
    os.pwrite(fd, buf, (n % 10) * 65536)
    got = os.pread(fd, 65536, ((n + 3) % 10) * 65536)
    if len(got) != 65536:
        sys.exit("short read")
    n += 1
print("%d rounds" % n)
P
ok $? "a handle that stays open reads and writes without error while others open and close the file"
touch "$WORK/stop"; wait 2>/dev/null
mountpoint -q "$MNT"; ok $? "still mounted at the end"
fusermount3 -u "$MNT" 2>/dev/null
for _ in $(seq 1 50); do pgrep -f "nfs-fuse .*$MNT" >/dev/null || break; sleep 0.2; done
! pgrep -f "nfs-fuse .*$MNT" >/dev/null; ok $? "the daemon exits after unmount"
echo "1..$n"
exit $failed
