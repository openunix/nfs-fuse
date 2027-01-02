#!/bin/bash
# NFSv3 UNSTABLE writes and COMMIT (counterpart of t0020).  Writes go out
# UNSTABLE and are kept until fsync, close (flush), a size change or enough data
# COMMITs them.
# The server's operation counters (/proc/net/rpc/nfsd) tell how many WRITEs
# and COMMITs it saw.  A test hook (NFS_FUSE_TEST_FLIP_VERIFIER) makes a COMMIT
# look like the server restarted, to see the data sent again.
#
# Same requirements as t0012; skipped (exit 77) when they are not met.

skip() { echo "SKIP: $*"; exit 77; }

if [ "$(id -u)" != 0 ] && command -v sudo >/dev/null && sudo -n true 2>/dev/null; then
	exec sudo -n "$0" "$@"
fi
[ "$(id -u)" = 0 ]            || skip "needs root"
[ -c /dev/fuse ]              || skip "no /dev/fuse"
command -v fusermount3 >/dev/null || skip "no fusermount3"
command -v exportfs >/dev/null    || skip "no exportfs (nfs-utils)"
command -v python3 >/dev/null     || skip "needs python3"
grep -q '^proc3' /proc/net/rpc/nfsd 2>/dev/null || skip "no NFS server statistics"
command -v rpcinfo >/dev/null && rpcinfo -t 127.0.0.1 mountd 3 >/dev/null 2>&1 || skip "no mountd v3"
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
chmod 755 "$WORK" "$EXPORT"

cleanup() {
	fusermount3 -u "$MNT" 2>/dev/null || umount -l "$MNT" 2>/dev/null
	exportfs -u "127.0.0.1:$EXPORT" 2>/dev/null
	rm -rf "$WORK"
}
trap cleanup EXIT

exportfs -o rw,insecure,no_root_squash,fsid=97 "127.0.0.1:$EXPORT" || skip "exportfs failed"

n=0; failed=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed=1; fi; }
# server counters: procedure 7 is WRITE, 21 is COMMIT (the numbers of RFC 1813)
ops() { awk -v i=$((3 + $1)) '/^proc3 / {print $i}' /proc/net/rpc/nfsd; }
commits() { ops 21; }
writes() { ops 7; }

mount_nfs() {		# [env assignment ...]
	env "$@" "$BIN" -o nfsvers=3 "127.0.0.1:$EXPORT" "$MNT"
	for _ in $(seq 1 50); do mountpoint -q "$MNT" && return 0; sleep 0.2; done
	return 1
}
umount_nfs() {
	fusermount3 -u "$MNT"
	for _ in $(seq 1 50); do mountpoint -q "$MNT" || return 0; sleep 0.2; done
	return 1
}

mount_nfs X=1;                                  ok $? "mounted over NFSv3"

# --- close commits
head -c 3145728 /dev/urandom > "$WORK/data3m"
c0=$(commits); w0=$(writes)
cp "$WORK/data3m" "$MNT/f1"
c1=$(commits); w1=$(writes)
cmp -s "$WORK/data3m" "$EXPORT/f1";             ok $? "3 MB written through the mount are on the server"
[ $((c1 - c0)) -ge 1 ];                         ok $? "close sent a COMMIT ($((c1 - c0)) COMMITs, $((w1 - w0)) WRITEs)"
[ $((c1 - c0)) -le 2 ];                         ok $? "one COMMIT for the file, not one per write"
WRITES_PLAIN=$((w1 - w0))

# --- fsync commits before the close: look at the counter between the two
c0=$(commits)
python3 - "$MNT/f2" "$WORK/ready" "$WORK/go" <<'PY' &
import os, sys, time
fd = os.open(sys.argv[1], os.O_WRONLY | os.O_CREAT, 0o644)
os.write(fd, b'x' * 100000)
os.fsync(fd)
open(sys.argv[2], 'w').close()
for _ in range(200):
    if os.path.exists(sys.argv[3]):
        break
    time.sleep(0.1)
os.close(fd)
PY
writer=$!
for _ in $(seq 1 100); do [ -e "$WORK/ready" ] && break; sleep 0.1; done
c1=$(commits)
touch "$WORK/go"; wait $writer
[ $((c1 - c0)) -ge 1 ];                         ok $? "fsync sent a COMMIT before the file was closed"
[ "$(stat -c %s "$EXPORT/f2")" = 100000 ];      ok $? "fsync'ed file has its size on the server"

# --- more than the memory cap: committed on the way, not only at the end
head -c 12582912 /dev/urandom > "$WORK/data12m"
c0=$(commits)
cp "$WORK/data12m" "$MNT/f3"
c1=$(commits)
cmp -s "$WORK/data12m" "$EXPORT/f3";            ok $? "12 MB are on the server"
[ $((c1 - c0)) -ge 3 ];                         ok $? "COMMITs while writing ($((c1 - c0)) for 12 MB)"

# --- overwriting and sparse writes
python3 - "$MNT/f4" <<'PY'
import os, sys
fd = os.open(sys.argv[1], os.O_RDWR | os.O_CREAT, 0o644)
os.pwrite(fd, b'a' * 70000, 0)
os.pwrite(fd, b'b' * 5000, 3000)
os.pwrite(fd, b'c' * 10, 200000)
os.close(fd)
PY
python3 - "$EXPORT/f4" <<'PY'
import sys
d = open(sys.argv[1], 'rb').read()
exp = bytearray(200010)
exp[0:70000] = b'a' * 70000
exp[3000:8000] = b'b' * 5000
exp[200000:200010] = b'c' * 10
sys.exit(0 if d == bytes(exp) else 1)
PY
ok $? "overlapping and sparse writes end up right"

# --- a truncate after writes must not be undone by a resend
python3 - "$MNT/f5" <<'PY'
import os, sys
fd = os.open(sys.argv[1], os.O_RDWR | os.O_CREAT, 0o644)
os.write(fd, bytes(range(256)) * 4096)
os.ftruncate(fd, 100000)
os.close(fd)
PY
[ "$(stat -c %s "$EXPORT/f5")" = 100000 ];      ok $? "truncate after writes keeps the new size"
python3 - "$EXPORT/f5" <<'PY'
import sys
d = open(sys.argv[1], 'rb').read()
sys.exit(0 if d == (bytes(range(256)) * 4096)[:100000] else 1)
PY
ok $? "and the data before it"

# --- two writers of one file at the same time
python3 - "$MNT/f6" <<'PY'
import os, sys
fa = os.open(sys.argv[1], os.O_WRONLY | os.O_CREAT, 0o644)
fb = os.open(sys.argv[1], os.O_WRONLY)
for i in range(20):
    os.pwrite(fa, bytes([65 + i % 26]) * 4096, i * 8192)
    os.pwrite(fb, bytes([97 + i % 26]) * 4096, i * 8192 + 4096)
os.close(fa)
os.close(fb)
PY
python3 - "$EXPORT/f6" <<'PY'
import sys
d = open(sys.argv[1], 'rb').read()
exp = b''.join(bytes([65 + i % 26]) * 4096 + bytes([97 + i % 26]) * 4096 for i in range(20))
sys.exit(0 if d == exp else 1)
PY
ok $? "two descriptors writing one file"

# --- unlink while it has unstable data: close still works
python3 - "$MNT/f7" <<'PY'
import os, sys
fd = os.open(sys.argv[1], os.O_WRONLY | os.O_CREAT, 0o644)
os.write(fd, b'z' * 50000)
os.unlink(sys.argv[1])
os.close(fd)
PY
ok $? "close after unlink does not fail"

# --- the server's write verifier changed (it restarted): data is sent again
umount_nfs;                                     ok $? "unmount"
mount_nfs NFS_FUSE_TEST_FLIP_VERIFIER=1;        ok $? "mounted again with the verifier hook"
c0=$(commits); w0=$(writes)
cp "$WORK/data3m" "$MNT/f8"
c1=$(commits); w1=$(writes)
cmp -s "$WORK/data3m" "$EXPORT/f8";             ok $? "data is right after a verifier change"
[ $((w1 - w0)) -gt "$WRITES_PLAIN" ];           ok $? "it was sent again ($((w1 - w0)) WRITEs, $WRITES_PLAIN without the change)"
[ $((c1 - c0)) -ge 1 ];                         ok $? "after a COMMIT"
cp "$WORK/data3m" "$MNT/f9"
cmp -s "$WORK/data3m" "$EXPORT/f9";             ok $? "the next file is written normally again"

umount_nfs;                                     ok $? "unmount"
sleep 1
! pgrep -f "nfs-fuse -o nfsvers=3 127.0.0.1:$EXPORT" >/dev/null; ok $? "the daemon exits after unmount"

exit $failed
