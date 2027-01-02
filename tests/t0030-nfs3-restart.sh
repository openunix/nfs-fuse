#!/bin/bash
# NFSv3 and a server restart (counterpart of t0022).  NFSv3 has no open state,
# so what has to survive is the connection, the file handles and the data that
# was written UNSTABLE but not yet committed: a restart changes the server's
# write verifier, and the client has to send that data again.
#
# Needs root and a Linux NFS server it may restart (nfs-server /
# nfs-kernel-server); skipped (exit 77) when not available.

skip() { echo "SKIP: $*"; exit 77; }

if [ "$(id -u)" != 0 ] && command -v sudo >/dev/null && sudo -n true 2>/dev/null; then
	exec sudo -n "$0" "$@"
fi
[ "$(id -u)" = 0 ]            || skip "needs root"
[ -c /dev/fuse ]              || skip "no /dev/fuse"
command -v fusermount3 >/dev/null || skip "no fusermount3"
command -v exportfs >/dev/null    || skip "no exportfs (nfs-utils)"
command -v python3 >/dev/null     || skip "needs python3"
command -v rpcinfo >/dev/null && rpcinfo -t 127.0.0.1 mountd 3 >/dev/null 2>&1 || skip "no mountd v3"
grep -q '^proc3' /proc/net/rpc/nfsd 2>/dev/null || skip "no NFS server statistics"
if systemctl is-active --quiet nfs-server 2>/dev/null; then UNIT=nfs-server
elif systemctl is-active --quiet nfs-kernel-server 2>/dev/null; then UNIT=nfs-kernel-server
else skip "no NFS server running (nfs-server / nfs-kernel-server)"; fi

BIN=$(cd "$(dirname "$0")/../fuse" && pwd)/nfs-fuse
[ -x "$BIN" ] || skip "nfs-fuse is not built"

export LC_ALL=C
WORK=$(mktemp -d)
EXPORT=$WORK/export
MNT=$WORK/mnt
mkdir -p "$EXPORT" "$MNT"
chmod 755 "$WORK" "$EXPORT"

restart_server() {
	# systemd refuses to start a unit that restarted too often (5 times in
	# 10 seconds), and the mount daemon is a dependency of the server
	systemctl stop "$UNIT"
	sleep 2
	systemctl reset-failed 'nfs-*' 2>/dev/null
	systemctl start "$UNIT" || { sleep 5; systemctl reset-failed 'nfs-*' 2>/dev/null; systemctl start "$UNIT"; }
	exportfs -o rw,insecure,no_root_squash,fsid=98 "127.0.0.1:$EXPORT"
}

cleanup() {
	exec 3>&- 4>&- 2>/dev/null
	fusermount3 -u "$MNT" 2>/dev/null || umount -l "$MNT" 2>/dev/null
	exportfs -u "127.0.0.1:$EXPORT" 2>/dev/null
	rm -rf "$WORK"
}
trap cleanup EXIT

exportfs -o rw,insecure,no_root_squash,fsid=98 "127.0.0.1:$EXPORT" || skip "exportfs failed"

echo base > "$EXPORT/a"
echo read-me > "$EXPORT/b"

"$BIN" -o nfsvers=3 "127.0.0.1:$EXPORT" "$MNT"
for _ in $(seq 1 50); do mountpoint -q "$MNT" && break; sleep 0.2; done

n=0; failed=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed=1; fi; }
T="timeout 120"
drop_caches() { sync; echo 3 > /proc/sys/vm/drop_caches 2>/dev/null; }
# WRITEs the server has seen (procedure 7 of RFC 1813)
writes() { awk '/^proc3 / {print $10}' /proc/net/rpc/nfsd; }

mountpoint -q "$MNT"; ok $? "mounted over NFSv3"

# A shell redirection closes a copy of the descriptor after each command, and
# every close() reaches the file system as a flush (a COMMIT).  A helper keeps
# the files open and writes only when it is told to:
#   open NAME | write NAME OFFSET TEXT | close NAME        (one word each)
coproc FILES { python3 -u -c '
import os, sys
fds = {}
for line in sys.stdin:
    w = line.split()
    try:
        if w[0] == "open":
            fds[w[1]] = os.open(sys.argv[1] + "/" + w[1], os.O_RDWR | os.O_CREAT)
        elif w[0] == "write":
            os.pwrite(fds[w[1]], w[3].encode(), int(w[2]))
        elif w[0] == "close":
            os.close(fds.pop(w[1]))
        print("done")
    except OSError as e:
        print("error", e.errno)
' "$MNT"; }
files() { echo "$*" >&"${FILES[1]}"; read -r -t 60 reply <&"${FILES[0]}"; [ "$reply" = done ]; }

exec 4<"$MNT/b"
files open a
files write a 0 one
# --- restart with data that is written but not committed ---
restart_server
W0=$(writes)			# the counters go on over a restart
files close a			# COMMIT sees the new verifier: the data is sent again
[ "$(writes)" -gt "$W0" ];                                        ok $? "the uncommitted data was sent again to the new server"
[ "$(head -c 3 "$EXPORT/a")" = one ];                             ok $? "the data is on the server"

# --- open files and the mount keep working ---
drop_caches
[ "$($T dd bs=1 count=7 <&4 2>/dev/null)" = read-me ];            ok $? "read on a file opened before the restart"
[ -n "$($T ls "$MNT")" ];                                         ok $? "the mount works after the restart"
echo new > "$MNT/created" 2>/dev/null
[ "$(cat "$EXPORT/created" 2>/dev/null)" = new ];                 ok $? "a new file can be created after the restart"

# --- a restart between two writes of a file that stays open ---
files open a
files write a 0 AAAAAAAA
restart_server
files write a 8 BBBB
files close a
[ "$(head -c 12 "$EXPORT/a")" = AAAAAAAABBBB ];                   ok $? "writes before and after a restart both reach the server"

# --- two restarts in a row ---
files open a
files write a 0 first
restart_server
restart_server
files write a 5 second
files close a
[ "$(head -c 11 "$EXPORT/a")" = firstsecond ];                    ok $? "data written around two restarts is on the server"

exec 4<&-
$T cat "$MNT/b" >/dev/null;                                     ok $? "new opens work"

fusermount3 -u "$MNT"; sleep 1
! pgrep -f "nfs-fuse .*$WORK" >/dev/null;                       ok $? "the daemon exits after unmount"

echo "1..$n"
exit $failed
