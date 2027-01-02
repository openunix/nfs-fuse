#!/bin/bash
# Small NFSv3 things: an IPv6 server address, the "retrans" option (a request
# that got no reply in time is sent again that many times) and the error of a
# request that still gets no reply.
# NFS_FUSE_TEST_TIMEOUTS names a file with a number; while it is above zero a
# request is sent and then treated as if its reply had not come in time.
#
# Same requirements as t0029 (plus an IPv6 loopback for the first part, which
# is skipped without it); skipped (exit 77) when they are not met.

skip() { echo "SKIP: $*"; exit 77; }

if [ "$(id -u)" != 0 ] && command -v sudo >/dev/null && sudo -n true 2>/dev/null; then
	exec sudo -n "$0" "$@"
fi
[ "$(id -u)" = 0 ]            || skip "needs root"
[ -c /dev/fuse ]              || skip "no /dev/fuse"
command -v fusermount3 >/dev/null || skip "no fusermount3"
command -v exportfs >/dev/null    || skip "no exportfs (nfs-utils)"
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
	exportfs -u "*:$EXPORT" 2>/dev/null
	rm -rf "$WORK"
}
trap cleanup EXIT

exportfs -o rw,insecure,no_root_squash,fsid=99 "127.0.0.1:$EXPORT" || skip "exportfs failed"

n=0; failed=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed=1; fi; }

mount_nfs() {		# SERVER OPTIONS [env assignment ...]
	local server=$1 opts=$2; shift 2
	env "$@" "$BIN" -o "$opts" "$server:$EXPORT" "$MNT"
	for _ in $(seq 1 50); do mountpoint -q "$MNT" && return 0; sleep 0.2; done
	return 1
}
umount_nfs() {
	fusermount3 -u "$MNT"
	for _ in $(seq 1 50); do mountpoint -q "$MNT" || return 0; sleep 0.2; done
}

echo hello > "$EXPORT/f"

# --- an IPv6 server address ---
if rpcinfo -p ::1 >/dev/null 2>&1; then
	exportfs -o rw,insecure,no_root_squash,fsid=99 "*:$EXPORT"
	mount_nfs "[::1]" nfsvers=3;					ok $? "mounted by an IPv6 address"
	[ "$(cat "$MNT/f" 2>/dev/null)" = hello ];			ok $? "a file is read over IPv6"
	umount_nfs
	exportfs -u "*:$EXPORT"
else
	echo "ok - (skipped: no IPv6 loopback)"
fi

# --- retrans: a request without a reply is sent again ---
TO=$WORK/timeouts
chmod 644 "$EXPORT/f"
mount_nfs 127.0.0.1 nfsvers=3,retrans=2 NFS_FUSE_TEST_TIMEOUTS=$TO;	ok $? "mounted with retrans=2"
echo 2 > "$TO"
chmod 600 "$MNT/f" 2>/dev/null;					ok $? "a request without a reply is sent again (2 times)"
[ "$(stat -c %a "$EXPORT/f")" = 600 ];				ok $? "the request took effect"
[ "$(cat "$TO")" = 0 ];						ok $? "the hook saw both timeouts"
echo 3 > "$TO"
chmod 640 "$MNT/f" 2>/dev/null;					[ $? != 0 ]; ok $? "a request without a reply for more than retrans times fails"
[ "$(stat -c %a "$EXPORT/f")" = 600 ] || [ "$(stat -c %a "$EXPORT/f")" = 640 ]; ok $? "the file is still in a sane state"
echo 0 > "$TO"
sleep 1
chmod 644 "$MNT/f" 2>/dev/null;					ok $? "the mount works after the failed request"
[ "$(stat -c %a "$EXPORT/f")" = 644 ];				ok $? "and changes the file"
umount_nfs

# --- the default (retrans=3) ---
mount_nfs 127.0.0.1 nfsvers=3 NFS_FUSE_TEST_TIMEOUTS=$TO;		ok $? "mounted with the default retrans"
echo 3 > "$TO"
chmod 600 "$MNT/f" 2>/dev/null;					ok $? "by default a request is sent again 3 times"
umount_nfs

echo "1..$n"
exit $failed
