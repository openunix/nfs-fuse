#!/bin/bash
# A file that is removed (or overwritten by rename) while it is open must stay
# usable until the last close: "silly rename" to .nfsXXXX, over NFSv4 and
# NFSv3.  A directory cannot be kept, but still reports st_nlink 0.
# (xfstests generic/035.)
#
# Needs root, /dev/fuse, fusermount3 and a running Linux NFS server (with
# mountd v3 for the NFSv3 round); skipped (exit 77) otherwise.

skip() { echo "SKIP: $*"; exit 77; }

if [ "$(id -u)" != 0 ] && command -v sudo >/dev/null && sudo -n true 2>/dev/null; then
	exec sudo -n "$0" "$@"
fi
[ "$(id -u)" = 0 ]            || skip "needs root"
[ -c /dev/fuse ]              || skip "no /dev/fuse"
command -v fusermount3 >/dev/null || skip "no fusermount3"
command -v exportfs >/dev/null    || skip "no exportfs (nfs-utils)"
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
	exec 3<&- 4<&- 2>/dev/null
	fusermount3 -u "$MNT" 2>/dev/null || umount -l "$MNT" 2>/dev/null
	exportfs -u "127.0.0.1:$EXPORT" 2>/dev/null
	rm -rf "$WORK"
}
trap cleanup EXIT

n=0; failed=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed=1; fi; }

hidden() { ls -A "$EXPORT/$1" | grep -c '^\.nfs'; }
# wait (at most 5 s) until the hidden file is gone
gone() { for _ in $(seq 1 25); do [ "$(hidden "$1")" = 0 ] && return 0; sleep 0.2; done; return 1; }

round() {
	local v=$1 fsid=$2
	echo "# NFSv$v"
	if [ "$v" = 3 ]; then
		command -v rpcinfo >/dev/null && rpcinfo -t 127.0.0.1 mountd 3 >/dev/null 2>&1 || { echo "ok - (skipped NFSv3: no mountd v3)"; return; }
	fi
	command rm -rf "$EXPORT"; mkdir -p "$EXPORT/d" "$EXPORT/dir1" "$EXPORT/dir2"
	exportfs -o rw,insecure,no_root_squash,fsid="$fsid" "127.0.0.1:$EXPORT" || skip "exportfs failed"
	"$BIN" -o nfsvers="$v",allow_other,default_permissions "127.0.0.1:$EXPORT" "$MNT"
	for _ in $(seq 1 50); do mountpoint -q "$MNT" && break; sleep 0.2; done
	mountpoint -q "$MNT"; ok $? "v$v: mounted"

	# unlink of an open file
	echo hello > "$MNT/d/a"
	exec 3<"$MNT/d/a"
	rm "$MNT/d/a"
	[ ! -e "$MNT/d/a" ];                                  ok $? "v$v: the name is gone after unlink"
	[ "$(cat <&3)" = hello ];                             ok $? "v$v: the open file can still be read"
	[ "$(stat -L -c %h /proc/$$/fd/3)" = 0 ];             ok $? "v$v: and has no links left"
	[ "$(hidden d)" = 1 ];                                ok $? "v$v: it is kept as .nfsXXXX on the server"
	exec 3<&-
	gone d;                                               ok $? "v$v: the hidden file is removed at close"

	# the file is written after unlink
	exec 3>"$MNT/d/w"
	rm "$MNT/d/w"
	echo data >&3
	exec 3>&-
	gone d;                                               ok $? "v$v: writing after unlink works, hidden file removed at close"

	# rename over an open file
	echo old > "$MNT/d/t"; echo new > "$MNT/d/s"
	exec 3<"$MNT/d/t"
	mv "$MNT/d/s" "$MNT/d/t"
	[ "$(cat "$MNT/d/t")" = new ];                        ok $? "v$v: the name has the new content after rename"
	[ "$(cat <&3)" = old ];                               ok $? "v$v: the overwritten open file still reads the old content"
	[ "$(stat -L -c %h /proc/$$/fd/3)" = 0 ];             ok $? "v$v: and has no links left"
	exec 3<&-
	gone d;                                               ok $? "v$v: hidden file removed at close"

	# several opens: removed only at the last close
	echo multi > "$MNT/d/m"
	exec 3<"$MNT/d/m" 4<"$MNT/d/m"
	rm "$MNT/d/m"
	exec 3<&-
	[ "$(hidden d)" = 1 ] && [ "$(cat <&4)" = multi ];    ok $? "v$v: kept while one open file is left"
	exec 4<&-
	gone d;                                               ok $? "v$v: removed at the last close"

	# nothing special without an open file, or with another link
	echo x > "$MNT/d/n"; rm "$MNT/d/n"
	[ "$(hidden d)" = 0 ] && [ ! -e "$MNT/d/n" ];         ok $? "v$v: a file that is not open is removed at once"
	echo link > "$MNT/d/l1"; ln "$MNT/d/l1" "$MNT/d/l2"
	exec 3<"$MNT/d/l1"
	rm "$MNT/d/l1"
	[ "$(cat "$MNT/d/l2")" = link ] && [ "$(cat <&3)" = link ]; ok $? "v$v: a file with another link stays reachable"
	exec 3<&-
	rm "$MNT/d/l2"

	# directories
	exec 3<"$MNT/dir1"
	rmdir "$MNT/dir1"
	[ "$(stat -L -c %h /proc/$$/fd/3)" = 0 ];             ok $? "v$v: an open directory that is removed has no links"
	exec 3<&-
	exec 3<"$MNT/dir2"; mkdir "$MNT/dir3"
	mv -T "$MNT/dir3" "$MNT/dir2"
	[ "$(stat -L -c %h /proc/$$/fd/3)" = 0 ];             ok $? "v$v: an open directory that is overwritten has no links"
	exec 3<&-

	mountpoint -q "$MNT";                                 ok $? "v$v: still mounted at the end"
	fusermount3 -u "$MNT" 2>/dev/null
	for _ in $(seq 1 50); do pgrep -f "nfs-fuse .*$MNT" >/dev/null || break; sleep 0.2; done
	exportfs -u "127.0.0.1:$EXPORT" 2>/dev/null
}

round 4 86
round 3 87

echo "1..$n"
exit $failed
