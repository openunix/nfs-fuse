#!/bin/bash
# NFSv4 recovery (milestone W4): files that are open when the NFS server
# restarts keep working.  The server is stopped and started again with a short
# lease and grace period; the client has to connect again, get a new client ID
# and open state again (reclaim during the grace period, or by name after it).
#
# Needs root and a Linux NFS server it may restart (nfs-server /
# nfs-kernel-server); skipped (exit 77) when not available.  The lease and
# grace times are restored to the defaults at the end.

skip() { echo "SKIP: $*"; exit 77; }

if [ "$(id -u)" != 0 ] && command -v sudo >/dev/null && sudo -n true 2>/dev/null; then
	exec sudo -n "$0" "$@"
fi
[ "$(id -u)" = 0 ]            || skip "needs root"
[ -c /dev/fuse ]              || skip "no /dev/fuse"
command -v fusermount3 >/dev/null || skip "no fusermount3"
command -v exportfs >/dev/null    || skip "no exportfs (nfs-utils)"
if systemctl is-active --quiet nfs-server 2>/dev/null; then UNIT=nfs-server
elif systemctl is-active --quiet nfs-kernel-server 2>/dev/null; then UNIT=nfs-kernel-server
else skip "no NFS server running (nfs-server / nfs-kernel-server)"; fi
[ -w /proc/fs/nfsd/nfsv4leasetime ] || skip "cannot set the NFSv4 lease time"

BIN=$(cd "$(dirname "$0")/../fuse" && pwd)/nfs-fuse
[ -x "$BIN" ] || skip "nfs-fuse is not built"

export LC_ALL=C
LEASE=15
GRACE=15
WORK=$(mktemp -d)
EXPORT=$WORK/export
MNT=$WORK/mnt
mkdir -p "$EXPORT" "$MNT"
chmod 755 "$WORK" "$EXPORT"

# Restart the server with the given lease and grace time and export again.
restart_server() {
	systemctl stop "$UNIT"
	echo "$1" > /proc/fs/nfsd/nfsv4leasetime
	echo "$2" > /proc/fs/nfsd/nfsv4gracetime
	systemctl start "$UNIT"
	exportfs -o rw,insecure,no_root_squash,fsid=85 "127.0.0.1:$EXPORT"
}

DEFLEASE=$(cat /proc/fs/nfsd/nfsv4leasetime)
DEFGRACE=$(cat /proc/fs/nfsd/nfsv4gracetime)

cleanup() {
	exec 3>&- 4>&- 2>/dev/null
	fusermount3 -u "$MNT" 2>/dev/null || umount -l "$MNT" 2>/dev/null
	exportfs -u "127.0.0.1:$EXPORT" 2>/dev/null
	restart_server "$DEFLEASE" "$DEFGRACE" 2>/dev/null
	exportfs -u "127.0.0.1:$EXPORT" 2>/dev/null
	rm -rf "$WORK"
}
trap cleanup EXIT

restart_server $LEASE $GRACE
sleep $((GRACE + 2))		# wait for the first grace period to end

echo base > "$EXPORT/a"
echo read-me > "$EXPORT/b"

"$BIN" -o nfsvers=4 "127.0.0.1:$EXPORT" "$MNT"
for _ in $(seq 1 50); do mountpoint -q "$MNT" && break; sleep 0.2; done

n=0; failed=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed=1; fi; }
T="timeout 120"
drop_caches() { sync; echo 3 > /proc/sys/vm/drop_caches 2>/dev/null; }

mountpoint -q "$MNT"; ok $? "mounted over NFSv4"

exec 3<>"$MNT/a"
exec 4<"$MNT/b"
echo one >&3
[ "$(head -c 3 "$EXPORT/a")" = one ]
ok $? "a write before the restart reaches the server"

# --- restart, then use the open files at once (inside the grace period) ---
restart_server $LEASE $GRACE
echo two-through-the-old-descriptor >&3 2>/dev/null; ok $? "write on a file opened before the restart (grace period)"
drop_caches
[ "$($T dd bs=1 count=7 <&4 2>/dev/null)" = read-me ];            ok $? "read on a file opened before the restart (grace period)"
[ -n "$($T ls "$MNT")" ];                                        ok $? "the mount works after the restart"
echo new > "$MNT/created-in-grace" 2>/dev/null
[ "$(cat "$EXPORT/created-in-grace" 2>/dev/null)" = new ];       ok $? "a new file can be created after the restart"

sleep $((GRACE + 2))
echo three >&3;                                                  ok $? "write after the grace period"
exec 3>&-
grep -q two-through "$EXPORT/a" && grep -q three "$EXPORT/a";    ok $? "the server has the data written around the restart"

# --- a restart that is over before the first request (reclaim is no longer
#     possible: the file is opened again by name) ---
exec 3<>"$MNT/a"
restart_server $LEASE $GRACE
sleep $((GRACE + LEASE + 3))
echo four >&3;                                                   ok $? "write after the restart and its grace period"
exec 3>&-
grep -q four "$EXPORT/a";                                        ok $? "the data written after a late recovery reached the server"

# --- the file was renamed meanwhile: the open continues without a name ---
exec 3<>"$MNT/a"
mv "$EXPORT/a" "$EXPORT/a-renamed"
restart_server $LEASE $GRACE
sleep $((GRACE + LEASE + 3))
echo five >&3;                                                   ok $? "write on a renamed file after a restart"
exec 3>&-
grep -q five "$EXPORT/a-renamed";                                ok $? "the renamed file has the data"

exec 4<&-
$T cat "$MNT/b" >/dev/null;                                      ok $? "new opens work"

fusermount3 -u "$MNT"; sleep 1
! pgrep -f "nfs-fuse .*$WORK" >/dev/null;                        ok $? "the daemon exits after unmount"

echo "1..$n"
exit $failed
