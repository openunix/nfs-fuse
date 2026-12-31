#!/bin/bash
# Export a larger and more awkward tree over NFSv4, mount it with nfs-fuse and
# compare it with the export: the project's own source tree (a copy of it) plus
# a synthetic tree with deep paths, wide directories, long and odd names,
# every file type, hard links, symlinks, sparse and block-edge sizes.
#
# Compared: the listing (type, mode, uid, gid, size, mtime, nlink, link
# target), the content (sha256 of every file), random-offset reads, repeated
# listings and parallel readers.  Same requirements as t0012; skipped (77)
# when they are not met.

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

HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(cd "$HERE/.." && pwd)
BIN=$SRC/fuse/nfs-fuse
[ -x "$BIN" ] || BIN=$(cd "$HERE/../fuse" 2>/dev/null && pwd)/nfs-fuse
[ -x "$BIN" ] || skip "nfs-fuse is not built"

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

# --- 1. the project's own tree (without VCS data and files that change while we run)
mkdir "$EXPORT/code"
(cd "$SRC" && tar cf - --exclude=.git --exclude=autom4te.cache --exclude='*.log' \
	--exclude='*.trs' --exclude='nfs-fuse-[0-9]*' .) | (cd "$EXPORT/code" && tar xf -)

# --- 2. a synthetic tree
S=$EXPORT/synthetic
mkdir "$S"
# deep path
d=$S/deep; for i in $(seq 1 30); do d=$d/d$i; done; mkdir -p "$d"; echo bottom > "$d/file"
# wide directory (several READDIR round trips)
mkdir "$S/wide"; (cd "$S/wide" && seq 1 3000 | sed 's/^/a_file_with_a_fairly_long_name_to_fill_the_reply_buffer_/' | xargs touch)
# names
mkdir "$S/names"; (cd "$S/names" &&
	n255=$(printf 'n%.0s' $(seq 1 255)); echo long > "$n255"
	echo a > "with space"; echo b > "-leading-dash"; echo c > "quote'and\"double"
	echo d > 'ünïcödé-名前'; echo e > ".hidden"; echo f > 'semi;colon$dollar`tick`'
	printf x > 'tab	in-name')
# sizes at block and rsize edges, empty, sparse
mkdir "$S/sizes"; (cd "$S/sizes" && : > empty && printf x > one
	for sz in 4095 4096 4097 65535 65536 65537 131072 1048577; do head -c $sz /dev/urandom > "s$sz"; done
	truncate -s 20M sparse && printf 'tail' | dd of=sparse bs=1 seek=$((20*1024*1024-4)) conv=notrunc 2>/dev/null)
# modes and owners
mkdir "$S/modes"; (cd "$S/modes" && for m in 000 400 640 644 755 4755 2755 1777 7777; do echo "$m" > "f$m"; chmod $m "f$m"; done
	mkdir sticky && chmod 1777 sticky; mkdir setgid && chmod 2775 setgid
	echo o > owned; chown 1234:5678 owned; echo p > owned2; chown 0:5678 owned2)
# links and special files
mkdir "$S/links"; (cd "$S/links" && echo target > t && ln t hard && ln -s t rel && ln -s /etc/hostname abs &&
	ln -s nowhere dangling && ln -s ../sizes dirlink && ln -s "$(printf 'x%.0s' $(seq 1 200))" longlink
	mkfifo fifo && mknod chr c 1 3 && mknod blk b 7 0)

exportfs -o rw,insecure,no_root_squash,fsid=79 "127.0.0.1:$EXPORT" || skip "exportfs failed"

"$BIN" -o nfsvers=4 "127.0.0.1:$EXPORT" "$MNT"
for _ in $(seq 1 50); do mountpoint -q "$MNT" && break; sleep 0.2; done

n=0; failed=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed=1; fi; }
T="timeout 300"

# type, permission bits, uid, gid, size, mtime with nanoseconds, link count, link target
manifest() { (cd "$1/$2" && $T find . -mindepth 1 -printf '%p\t%y\t%m\t%U\t%G\t%s\t%T@\t%n\t%l\n' | LC_ALL=C sort); }
sums()     { (cd "$1/$2" && $T find . -type f -print0 | LC_ALL=C sort -z | xargs -0 -r $T sha256sum); }
# report the first lines that differ, so a failure says what is wrong
cmp_report() { diff <("$@" "$EXPORT" "$tree") <("$@" "$MNT" "$tree") | head -n 6 | sed 's/^/#   /'; }

mountpoint -q "$MNT"; ok $? "mounted over NFSv4"

for tree in code synthetic; do
	files=$(find "$EXPORT/$tree" -mindepth 1 | wc -l)
	[ "$(find "$MNT/$tree" -mindepth 1 2>/dev/null | wc -l)" = "$files" ]
	ok $? "$tree: same number of entries ($files)"
	[ "$(manifest "$EXPORT" $tree)" = "$(manifest "$MNT" $tree)" ] || cmp_report manifest
	[ "$(manifest "$EXPORT" $tree)" = "$(manifest "$MNT" $tree)" ]
	ok $? "$tree: type, mode, owner, size, mtime, nlink and link target of every entry"
	[ "$(sums "$EXPORT" $tree)" = "$(sums "$MNT" $tree)" ] || cmp_report sums
	[ "$(sums "$EXPORT" $tree)" = "$(sums "$MNT" $tree)" ]
	ok $? "$tree: sha256 of every file"
done

# a second listing must give the same answer (cookie verifier and attribute cache)
[ "$(manifest "$MNT" synthetic)" = "$(manifest "$MNT" synthetic)" ]; ok $? "repeated listings are stable"
[ "$($T ls -f "$MNT/synthetic/wide" | grep -vc '^\.\.\?$')" = 3000 ]; ok $? "wide directory lists all 3000 entries"

# symlink handling
[ "$(readlink "$MNT/synthetic/links/rel")" = t ];                      ok $? "relative symlink target"
[ "$(readlink "$MNT/synthetic/links/abs")" = /etc/hostname ];          ok $? "absolute symlink target is returned unchanged"
[ "$(readlink "$MNT/synthetic/links/longlink" | wc -c)" = 201 ];       ok $? "200 byte symlink target"
[ "$(cat "$MNT/synthetic/links/rel")" = target ];                      ok $? "read through a relative symlink"
[ "$(ls "$MNT/synthetic/links/dirlink" | wc -l)" = "$(ls "$EXPORT/synthetic/sizes" | wc -l)" ]; ok $? "list through a directory symlink"
[ "$(stat -c %h "$MNT/synthetic/links/t")" = 2 ];                      ok $? "hard link count"
[ "$(stat -c %i "$MNT/synthetic/links/t")" = "$(stat -c %i "$MNT/synthetic/links/hard")" ]; ok $? "hard links share an inode number"

# deep path and sparse file
[ "$($T cat "$MNT/synthetic/deep/$(seq -s/ -f d%g 1 30)/file")" = bottom ]; ok $? "30 levels deep"
[ "$($T tail -c 4 "$MNT/synthetic/sizes/sparse")" = tail ];            ok $? "read the end of a 20 MB sparse file"
[ "$($T head -c 1048576 "$MNT/synthetic/sizes/sparse" | tr -d '\0' | wc -c)" = 0 ]; ok $? "holes read as zeros"

# random reads: offsets and lengths that straddle rsize and page boundaries
bad=0
for f in synthetic/sizes/s1048577 synthetic/sizes/sparse; do
	size=$(stat -c %s "$EXPORT/$f")
	for _ in $(seq 1 60); do
		off=$(( (RANDOM * 32768 + RANDOM) % size )); len=$(( RANDOM % 200000 + 1 ))
		a=$(dd if="$EXPORT/$f" bs=1M skip=$off count=$len iflag=skip_bytes,count_bytes 2>/dev/null | sha256sum)
		b=$($T dd if="$MNT/$f" bs=1M skip=$off count=$len iflag=skip_bytes,count_bytes 2>/dev/null | sha256sum)
		[ "$a" = "$b" ] || { bad=1; echo "#   $f offset $off length $len differs"; }
	done
done
[ $bad = 0 ]; ok $? "120 random-offset reads match"

# whole-tree readers at the same time; a reader that disagrees says how
sums "$EXPORT" code > "$WORK/ref.sum" 2>&1
for i in 1 2 3 4; do
	sums "$MNT" code > "$WORK/reader$i.sum" 2> "$WORK/reader$i.err" &
done
wait
bad=0
for i in 1 2 3 4; do
	if ! cmp -s "$WORK/ref.sum" "$WORK/reader$i.sum" || [ -s "$WORK/reader$i.err" ]; then
		bad=1
		echo "#   reader $i differs:"
		diff "$WORK/ref.sum" "$WORK/reader$i.sum" | head -n 6 | sed 's/^/#     /'
		head -n 6 "$WORK/reader$i.err" | sed 's/^/#     stderr: /'
	fi
done
[ $bad = 0 ];                                                          ok $? "4 parallel readers of the code tree agree"

# errors
$T cat "$MNT/synthetic/names/nonexistent" >/dev/null 2>&1; [ $? = 1 ]; ok $? "missing file in a subdirectory gives ENOENT"
$T ls "$MNT/synthetic/names/with space/x" >/dev/null 2>&1; [ $? != 0 ]; ok $? "a file used as a directory gives an error"
$T cat "$MNT/synthetic/links/dangling" >/dev/null 2>&1; [ $? = 1 ];    ok $? "dangling symlink gives ENOENT"
[ "$(stat -c %s "$MNT/code" 2>/dev/null)" = "$(stat -c %s "$EXPORT/code")" ]; ok $? "directory size is passed through"

# readdir returns "." and ".."
[ "$($T ls -fa "$MNT/synthetic/names" | grep -c '^\.\.\?$')" = 2 ]; ok $? "readdir returns . and .."

# the mount must still be alive
mountpoint -q "$MNT"; ok $? "still mounted at the end"

echo "1..$n"
exit $failed
