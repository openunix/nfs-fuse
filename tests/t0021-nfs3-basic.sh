#!/bin/bash
# Mount a local export with nfs-fuse over NFSv3 and check the main paths:
# root listing (readdirplus), lookup, attributes, read, create/write, the
# namespace operations, time stamps (touch -d), truncate and fsync.
# Regression tests for issues #13 (root listing) and #14 (touch -d, writes).
#
# Needs root, /dev/fuse, fusermount3, a running Linux NFS server that serves
# NFSv3 (mountd and rpcbind); skipped (exit 77) when those are not available.

skip() { echo "SKIP: $*"; exit 77; }

if [ "$(id -u)" != 0 ] && command -v sudo >/dev/null && sudo -n true 2>/dev/null; then
	exec sudo -n "$0" "$@"
fi
[ "$(id -u)" = 0 ]            || skip "needs root"
[ -c /dev/fuse ]              || skip "no /dev/fuse"
command -v fusermount3 >/dev/null || skip "no fusermount3"
command -v exportfs >/dev/null    || skip "no exportfs (nfs-utils)"
command -v rpcinfo >/dev/null     || skip "no rpcinfo"
systemctl is-active --quiet nfs-server 2>/dev/null ||
systemctl is-active --quiet nfs-kernel-server 2>/dev/null ||
	skip "no NFS server running (nfs-server / nfs-kernel-server)"
rpcinfo -t 127.0.0.1 nfs 3 >/dev/null 2>&1   || skip "the NFS server does not serve NFSv3"
rpcinfo -t 127.0.0.1 mountd 3 >/dev/null 2>&1 || skip "no mountd v3"

BIN=$(cd "$(dirname "$0")/../fuse" && pwd)/nfs-fuse
[ -x "$BIN" ] || skip "nfs-fuse is not built"

export LC_ALL=C
WORK=$(mktemp -d)
EXPORT=$WORK/export
MNT=$WORK/mnt
mkdir -p "$EXPORT" "$MNT"
chmod 755 "$WORK"

cleanup() {
	fusermount3 -u "$MNT" 2>/dev/null || umount -l "$MNT" 2>/dev/null
	exportfs -u "127.0.0.1:$EXPORT" 2>/dev/null
	rm -rf "$WORK"
}
trap cleanup EXIT

mkdir -p "$EXPORT/dir/sub"
echo hello > "$EXPORT/hello.txt"; chmod 640 "$EXPORT/hello.txt"
echo nested > "$EXPORT/dir/sub/n.txt"
head -c 2000000 /dev/urandom > "$EXPORT/big.bin"
ln -s hello.txt "$EXPORT/link"
for i in $(seq 1 200); do : > "$EXPORT/dir/f$i"; done

exportfs -o rw,insecure,no_root_squash,fsid=84 "127.0.0.1:$EXPORT" || skip "exportfs failed"

"$BIN" -o nfsvers=3 "127.0.0.1:$EXPORT" "$MNT"
for _ in $(seq 1 50); do mountpoint -q "$MNT" && break; sleep 0.2; done

n=0; failed=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed=1; fi; }
T="timeout 30"

mountpoint -q "$MNT"; ok $? "mounted over NFSv3"

# --- reading -------------------------------------------------------------
[ "$($T ls -A "$MNT" | tr '\n' ' ')" = "big.bin dir hello.txt link " ]; ok $? "the root directory is listed (#13)"
[ "$($T ls -a "$MNT" | head -2 | tr '\n' ' ')" = ". .. " ];           ok $? "ls -a shows . and .."
[ "$(cd "$EXPORT" && find . | sort)" = "$(cd "$MNT" && $T find . | sort)" ]; ok $? "find lists the same tree as the export"
[ "$($T ls "$MNT/dir" | wc -l)" = 201 ];                              ok $? "directory with 201 entries is listed completely"
[ "$(cd "$EXPORT" && sha256sum big.bin hello.txt dir/sub/n.txt)" = \
  "$(cd "$MNT" && $T sha256sum big.bin hello.txt dir/sub/n.txt)" ];   ok $? "file contents match (2 MB file)"
[ "$($T readlink "$MNT/link")" = hello.txt ];                         ok $? "readlink"
for f in hello.txt big.bin dir dir/sub; do
	[ "$(stat -c '%a %u %g %s %Y %h' "$EXPORT/$f")" = "$(stat -c '%a %u %g %s %Y %h' "$MNT/$f")" ]
	ok $? "attributes of $f match the server"
done
$T cat "$MNT/nonexistent" >/dev/null 2>&1; [ $? = 1 ];                ok $? "missing file gives ENOENT"
$T df "$MNT" >/dev/null 2>&1;                                         ok $? "statfs"

# --- writing -------------------------------------------------------------
head -c 3000000 /dev/urandom > "$WORK/src.bin"
$T cp "$WORK/src.bin" "$MNT/new.bin"; ok $? "create and write a 3 MB file"
[ "$(sha256sum < "$WORK/src.bin")" = "$(sha256sum < "$EXPORT/new.bin")" ]; ok $? "the server has the same data"
echo more >> "$MNT/hello.txt"
[ "$(cat "$EXPORT/hello.txt")" = "$(printf 'hello\nmore')" ];          ok $? "append"
$T truncate -s 10 "$MNT/new.bin"
[ "$(stat -c %s "$EXPORT/new.bin")" = 10 ];                           ok $? "truncate"
printf abc | $T dd of="$MNT/hello.txt" conv=notrunc,fsync 2>/dev/null
[ "$(head -c 3 "$EXPORT/hello.txt")" = abc ];                         ok $? "write with fsync reaches the server"

# --- namespace -----------------------------------------------------------
$T mkdir "$MNT/d1" && [ -d "$EXPORT/d1" ];                            ok $? "mkdir"
: > "$MNT/d1/f" && [ -f "$EXPORT/d1/f" ];                             ok $? "create an empty file"
$T mv "$MNT/d1/f" "$MNT/d1/g" && [ -f "$EXPORT/d1/g" ] && [ ! -e "$EXPORT/d1/f" ]; ok $? "rename"
$T ln "$MNT/d1/g" "$MNT/d1/h" && [ "$(stat -c %h "$EXPORT/d1/g")" = 2 ]; ok $? "hard link"
$T ln -s g "$MNT/d1/s" && [ "$(readlink "$EXPORT/d1/s")" = g ];       ok $? "symlink"
$T mkfifo "$MNT/d1/p" && [ -p "$EXPORT/d1/p" ];                       ok $? "mknod (fifo)"
$T rm "$MNT/d1/h" "$MNT/d1/s" "$MNT/d1/p" && [ ! -e "$EXPORT/d1/h" ]; ok $? "unlink"
$T rmdir "$MNT/d1" 2>/dev/null; [ -d "$EXPORT/d1" ];                  ok $? "rmdir of a non-empty directory fails"
$T rm "$MNT/d1/g" && $T rmdir "$MNT/d1" && [ ! -e "$EXPORT/d1" ];     ok $? "rmdir"

# --- attributes ----------------------------------------------------------
$T chmod 600 "$MNT/hello.txt" && [ "$(stat -c %a "$EXPORT/hello.txt")" = 600 ]; ok $? "chmod"
$T touch -d '2020-01-02 03:04:05 UTC' "$MNT/hello.txt"
[ "$(stat -c %Y "$EXPORT/hello.txt")" = 1577934245 ];                 ok $? "touch -d sets the modification time (#14)"
$T touch -a -d '2019-05-06 07:08:09 UTC' "$MNT/hello.txt"
[ "$(stat -c %X "$EXPORT/hello.txt")" = 1557126489 ] && [ "$(stat -c %Y "$EXPORT/hello.txt")" = 1577934245 ]
ok $? "touch -a -d sets only the access time"
before=$(date +%s); $T touch "$MNT/hello.txt"
[ "$(stat -c %Y "$EXPORT/hello.txt")" -ge $((before - 1)) ];          ok $? "plain touch sets the time to now"

# --- truncate on open, mknod of a regular file, time stamps ---------------
echo 0123456789 > "$EXPORT/trunc.txt"
: > "$MNT/trunc.txt"
[ "$(stat -c %s "$EXPORT/trunc.txt")" = 0 ];                          ok $? "open with O_TRUNC empties the file on the server"
echo old > "$EXPORT/trunc2.txt"
python3 -c "import os; os.close(os.open('$MNT/trunc2.txt', os.O_WRONLY | os.O_TRUNC))" 2>/dev/null
[ "$(stat -c %s "$EXPORT/trunc2.txt")" = 0 ];                         ok $? "O_TRUNC without writing truncates too"
python3 -c "import os, stat; os.mknod('$MNT/reg', stat.S_IFREG | 0o640)" 2>/dev/null
[ -f "$EXPORT/reg" ] && [ "$(stat -c %a "$EXPORT/reg")" = 640 ];     ok $? "mknod of a regular file creates it"
echo data > "$MNT/times"; sync
[ "$(stat -c '%y %z' "$MNT/times")" = "$(stat -c '%y %z' "$EXPORT/times")" ]; ok $? "mtime and ctime with nanoseconds are the server's"

# --- concurrency and shutdown -------------------------------------------
for _ in 1 2 3 4; do
	( [ "$($T sha256sum < "$MNT/big.bin")" = "$(sha256sum < "$EXPORT/big.bin")" ] || touch "$WORK/bad" ) &
done
wait; [ ! -e "$WORK/bad" ];                                           ok $? "concurrent reads are correct"

fusermount3 -u "$MNT"; sleep 1
! pgrep -f "nfs-fuse .*$WORK" >/dev/null;                             ok $? "the daemon exits after unmount"

echo "1..$n"
exit $failed
