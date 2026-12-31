#!/bin/bash
# Mount a local export with nfs-fuse over NFSv4 and check the read-only paths:
# lookup, getattr, readdir(plus), readlink, read, statfs and error handling.
#
# Needs root, /dev/fuse, fusermount3 and a running Linux NFS server (the same
# as t0011); skipped (exit 77) when those are not available.

skip() { echo "SKIP: $*"; exit 77; }

# become root if we can (CI runs as an unprivileged user with passwordless sudo)
if [ "$(id -u)" != 0 ] && command -v sudo >/dev/null && sudo -n true 2>/dev/null; then
	exec sudo -n "$0" "$@"
fi
[ "$(id -u)" = 0 ]            || skip "needs root"
[ -c /dev/fuse ]              || skip "no /dev/fuse"
command -v fusermount3 >/dev/null || skip "no fusermount3"
command -v exportfs >/dev/null    || skip "no exportfs (nfs-utils)"
# the unit is nfs-server on RHEL and nfs-kernel-server on Debian/Ubuntu
systemctl is-active --quiet nfs-server 2>/dev/null ||
systemctl is-active --quiet nfs-kernel-server 2>/dev/null ||
	skip "no NFS server running (nfs-server / nfs-kernel-server)"

BIN=$(cd "$(dirname "$0")/../fuse" && pwd)/nfs-fuse
[ -x "$BIN" ] || skip "nfs-fuse is not built"

WORK=$(mktemp -d)
EXPORT=$WORK/export
MNT=$WORK/mnt
mkdir -p "$EXPORT/dir/sub" "$MNT"
chmod 755 "$WORK"

cleanup() {
	fusermount3 -u "$MNT" 2>/dev/null || umount -l "$MNT" 2>/dev/null
	exportfs -u "127.0.0.1:$EXPORT" 2>/dev/null
	rm -rf "$WORK"
}
trap cleanup EXIT

echo hello > "$EXPORT/hello.txt"; chmod 640 "$EXPORT/hello.txt"
echo nested > "$EXPORT/dir/sub/n.txt"
head -c 2000000 /dev/urandom > "$EXPORT/big.bin"
ln -s hello.txt "$EXPORT/link"
for i in $(seq 1 200); do : > "$EXPORT/dir/f$i"; done

exportfs -o rw,insecure,no_root_squash,fsid=78 "127.0.0.1:$EXPORT" || skip "exportfs failed"

"$BIN" -o nfsvers=4 "127.0.0.1:$EXPORT" "$MNT"
for _ in $(seq 1 50); do mountpoint -q "$MNT" && break; sleep 0.2; done

n=0; failed=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed=1; fi; }
T="timeout 30"

mountpoint -q "$MNT"; ok $? "mounted over NFSv4"
[ "$(cd "$EXPORT" && find . | sort)" = "$(cd "$MNT" && $T find . | sort)" ]; ok $? "find lists the same tree as the export"
if [ $failed = 1 ]; then
	echo "# DEBUG export vs mount listing:"; diff <(cd "$EXPORT" && find . | sort) <(cd "$MNT" && $T find . 2>&1 | sort) | head -20 | sed 's/^/# /'
	echo "# DEBUG ls -fa mount root:"; $T ls -fa "$MNT" 2>&1 | head -20 | sed 's/^/# /'
	echo "# DEBUG uname: $(uname -r)  fuse: $(fusermount3 -V 2>&1)  ls: $(ls --version 2>&1 | head -1)"
fi
[ "$($T ls "$MNT/dir" | wc -l)" = 201 ];                     ok $? "directory with 201 entries is listed completely"
[ "$(cd "$EXPORT" && sha256sum big.bin hello.txt dir/sub/n.txt)" = \
  "$(cd "$MNT" && $T sha256sum big.bin hello.txt dir/sub/n.txt)" ]; ok $? "file contents match (2 MB file)"
[ "$($T readlink "$MNT/link")" = hello.txt ];                ok $? "readlink"
[ "$($T cat "$MNT/link")" = hello ];                         ok $? "read through a symlink"
for f in hello.txt big.bin dir dir/sub; do
	[ "$(stat -c '%a %u %g %s %Y %h' "$EXPORT/$f")" = "$(stat -c '%a %u %g %s %Y %h' "$MNT/$f")" ]
	ok $? "attributes of $f match the server"
done
$T cat "$MNT/nonexistent" >/dev/null 2>&1; [ $? = 1 ];       ok $? "missing file gives ENOENT"
$T df "$MNT" >/dev/null 2>&1;                                ok $? "statfs"
[ "$($T dd if="$MNT/big.bin" bs=4096 skip=100 count=3 2>/dev/null | sha256sum)" = \
  "$(dd if="$EXPORT/big.bin" bs=4096 skip=100 count=3 2>/dev/null | sha256sum)" ]; ok $? "read at an offset"
bad=0
for _ in 1 2 3 4 5 6; do
	( [ "$($T sha256sum < "$MNT/big.bin")" = "$(sha256sum < "$EXPORT/big.bin")" ] || touch "$WORK/bad" ) &
done
wait; [ ! -e "$WORK/bad" ];                                  ok $? "concurrent reads are correct"

echo "1..$n"
exit $failed
