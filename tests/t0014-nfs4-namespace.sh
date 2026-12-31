#!/bin/bash
# NFSv4 namespace changes and setattr through nfs-fuse (write milestone W1):
# mkdir, rmdir, symlink, link, unlink, rename, mknod (fifo and device nodes),
# chmod, chown, truncate and utimes.  Every change made on the mount is checked
# against the export on the server side, and the POSIX error cases are checked.
#
# Creating and writing regular files needs OPEN state (milestone W2): until then
# they must fail cleanly with EROFS, which is checked here too.
#
# Same requirements as t0012; skipped (exit 77) when they are not met.

skip() { echo "SKIP: $*"; exit 77; }

# become root if we can (CI runs as an unprivileged user with passwordless sudo)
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
chmod 755 "$WORK" "$EXPORT"

cleanup() {
	fusermount3 -u "$MNT" 2>/dev/null || umount -l "$MNT" 2>/dev/null
	exportfs -u "127.0.0.1:$EXPORT" 2>/dev/null
	rm -rf "$WORK"
}
trap cleanup EXIT

# something to work on that was made on the server side
echo seed > "$EXPORT/seed"
echo other > "$EXPORT/other"
mkdir "$EXPORT/srcdir"; echo inner > "$EXPORT/srcdir/inner"

exportfs -o rw,insecure,no_root_squash,fsid=80 "127.0.0.1:$EXPORT" || skip "exportfs failed"
"$BIN" -o nfsvers=4 "127.0.0.1:$EXPORT" "$MNT"
for _ in $(seq 1 50); do mountpoint -q "$MNT" && break; sleep 0.2; done

n=0; failed=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed=1; fi; }
T="timeout 30"
command -v python3 >/dev/null || skip "needs python3 (checks errno values)"
# Run one system call and print its errno name (or OK).  Checking errno values
# instead of the text of coreutils' messages keeps the test independent of the
# coreutils flavour (GNU or uutils) and of the locale.
pyerr() { timeout 30 python3 - "$@" <<'PY'
import os, sys, errno
op, a = sys.argv[1], sys.argv[2:]
calls = {
    'mkdir':   lambda: os.mkdir(a[0]),
    'rmdir':   lambda: os.rmdir(a[0]),
    'unlink':  lambda: os.unlink(a[0]),
    'symlink': lambda: os.symlink(a[0], a[1]),
    'link':    lambda: os.link(a[0], a[1]),
    'mkfifo':  lambda: os.mkfifo(a[0]),
    'rename':  lambda: os.rename(a[0], a[1]),
    'chmod':   lambda: os.chmod(a[0], 0o600),
    'create':  lambda: os.close(os.open(a[0], os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o644)),
    'write':   lambda: os.write(os.open(a[0], os.O_WRONLY), b'x'),
}
try:
    calls[op]()
except OSError as e:
    print(errno.errorcode.get(e.errno, e.errno))
    sys.exit(0)
print('OK')
PY
}
expect() { local want=$1; shift; [ "$(pyerr "$@")" = "$want" ]; }
# a stat line as seen from the mount and from the server must be equal
same() { [ "$(stat -c "$1" "$MNT/$2")" = "$(stat -c "$1" "$EXPORT/$2")" ]; }

mountpoint -q "$MNT"; ok $? "mounted over NFSv4"

# ---- "." and ".." -------------------------------------------------------------
[ "$($T ls -fa "$MNT" | grep -c '^\.\.\?$')" = 2 ];                 ok $? "readdir returns . and .. in the root"
[ "$($T ls -fa "$MNT/srcdir" | grep -c '^\.\.\?$')" = 2 ];          ok $? "readdir returns . and .. in a subdirectory"
[ "$($T ls -fa "$MNT" | grep -vc '^\.\.\?$')" = "$(ls -f "$EXPORT" | grep -vc '^\.\.\?$')" ]; ok $? "no entry is lost or doubled next to them"
[ "$($T stat -c %i "$MNT/srcdir/..")" = "$($T stat -c %i "$MNT")" ]; ok $? ".. of a subdirectory is the root"

# ---- mkdir / rmdir -------------------------------------------------------------
$T mkdir "$MNT/d1";                          ok $? "mkdir"
[ -d "$EXPORT/d1" ] && same '%a %U %G' d1;   ok $? "mkdir: exists on the server with the same mode and owner"
$T mkdir -m 700 "$MNT/d2" && [ "$(stat -c %a "$EXPORT/d2")" = 700 ]; ok $? "mkdir -m 700"
$T mkdir -p "$MNT/p/q/r" && [ -d "$EXPORT/p/q/r" ];                  ok $? "mkdir -p (three levels)"
expect EEXIST mkdir "$MNT/d1";            ok $? "mkdir of an existing name gives EEXIST"
expect ENOENT mkdir "$MNT/none/x";        ok $? "mkdir below a missing directory gives ENOENT"
n255=$(printf 'n%.0s' $(seq 1 256))
expect ENAMETOOLONG mkdir "$MNT/$n255";   ok $? "mkdir with a 256 byte name gives ENAMETOOLONG"
$T rmdir "$MNT/d1" && [ ! -e "$EXPORT/d1" ]; ok $? "rmdir"
expect ENOTEMPTY rmdir "$MNT/srcdir";   ok $? "rmdir of a non-empty directory gives ENOTEMPTY"
expect ENOTDIR rmdir "$MNT/seed";         ok $? "rmdir of a file gives ENOTDIR"
expect ENOENT rmdir "$MNT/nonexistent";   ok $? "rmdir of a missing name gives ENOENT"
[ "$(stat -c %h "$MNT/p")" = "$(stat -c %h "$EXPORT/p")" ];          ok $? "directory link count follows mkdir"

# ---- symlink / unlink ------------------------------------------------------------
$T ln -s seed "$MNT/sl" && [ "$(readlink "$EXPORT/sl")" = seed ] && [ "$(readlink "$MNT/sl")" = seed ] && [ "$(cat "$MNT/sl")" = seed ]
ok $? "symlink: relative, visible on both sides, readable through"
$T ln -s /no/such/abs/target "$MNT/sl_abs" && [ "$(readlink "$EXPORT/sl_abs")" = /no/such/abs/target ]; ok $? "symlink: absolute dangling target"
long=$(printf 'x%.0s' $(seq 1 200)); $T ln -s "$long" "$MNT/sl_long" && [ "$(readlink "$MNT/sl_long")" = "$long" ]; ok $? "symlink: 200 byte target"
expect EEXIST symlink seed "$MNT/sl";     ok $? "symlink onto an existing name gives EEXIST"
same '%F %s' sl;                                 ok $? "symlink size and type match the server"
$T unlink "$MNT/sl" && [ ! -L "$EXPORT/sl" ];    ok $? "unlink of a symlink"
$T rm "$MNT/sl_abs" "$MNT/sl_long";              ok $? "rm of two more symlinks"
expect EISDIR unlink "$MNT/srcdir";       ok $? "unlink of a directory gives EISDIR"
expect ENOENT unlink "$MNT/nonexistent";  ok $? "unlink of a missing name gives ENOENT"

# ---- hard links ------------------------------------------------------------------
$T ln "$MNT/seed" "$MNT/hl"
[ "$(stat -c %h "$EXPORT/seed")" = 2 ] && [ "$(stat -c %h "$MNT/seed")" = 2 ] && [ "$(stat -c %i "$MNT/seed")" = "$(stat -c %i "$MNT/hl")" ]
ok $? "link: both names, same inode, link count 2 on both sides"
$T mkdir "$MNT/ld" && $T ln "$MNT/seed" "$MNT/ld/hl2" && [ "$(stat -c %h "$EXPORT/seed")" = 3 ]; ok $? "link into another directory"
$T unlink "$MNT/hl" && [ "$(stat -c %h "$EXPORT/seed")" = 2 ] && [ "$(cat "$MNT/seed")" = seed ]; ok $? "unlink of one name keeps the file"
expect EPERM link "$MNT/srcdir" "$MNT/dirlink"; ok $? "link to a directory gives EPERM"
expect EEXIST link "$MNT/seed" "$MNT/other";                ok $? "link onto an existing name gives EEXIST"
$T unlink "$MNT/ld/hl2"; $T rmdir "$MNT/ld"

# ---- special files ---------------------------------------------------------------
$T mkfifo "$MNT/ff" && [ -p "$EXPORT/ff" ] && [ -p "$MNT/ff" ];               ok $? "mknod: fifo"
$T mknod "$MNT/cc" c 1 3 && [ "$(stat -c '%F %t:%T' "$EXPORT/cc")" = "character special file 1:3" ]; ok $? "mknod: character device 1:3 on the server"
[ "$(stat -c '%F %t:%T' "$MNT/cc")" = "character special file 1:3" ];          ok $? "mknod: device numbers visible on the mount"
$T mknod "$MNT/bb" b 7 11 && [ "$(stat -c '%F %t:%T' "$MNT/bb")" = "block special file 7:b" ]; ok $? "mknod: block device 7:11"
$T mknod -m 600 "$MNT/ff2" p && [ "$(stat -c %a "$EXPORT/ff2")" = 600 ];       ok $? "mknod: mode is honoured"
expect EEXIST mkfifo "$MNT/ff";                                            ok $? "mknod onto an existing name gives EEXIST"
$T rm "$MNT/ff" "$MNT/ff2" "$MNT/cc" "$MNT/bb" && [ -z "$(ls "$EXPORT" | grep -E '^(ff|ff2|cc|bb)$')" ]; ok $? "special files can be removed"

# ---- rename ----------------------------------------------------------------------
$T mv "$MNT/other" "$MNT/other2" && [ ! -e "$EXPORT/other" ] && [ "$(cat "$EXPORT/other2")" = other ]; ok $? "rename a file in a directory"
$T mkdir "$MNT/to" && $T mv "$MNT/other2" "$MNT/to/moved" && [ "$(cat "$EXPORT/to/moved")" = other ]; ok $? "rename a file into another directory"
$T mv "$MNT/to" "$MNT/to2" && [ -d "$EXPORT/to2" ] && [ "$(cat "$MNT/to2/moved")" = other ];          ok $? "rename a directory, contents follow"
echo target > "$EXPORT/victim"; echo winner > "$EXPORT/winner"
$T mv "$MNT/winner" "$MNT/victim" && [ "$(cat "$EXPORT/victim")" = winner ] && [ ! -e "$EXPORT/winner" ]; ok $? "rename over an existing file replaces it"
# POSIX allows ENOTEMPTY or EEXIST here; the server's filesystem decides
e=$(pyerr rename "$MNT/to2" "$MNT/srcdir"); [ "$e" = ENOTEMPTY ] || [ "$e" = EEXIST ]; ok $? "rename a directory onto a non-empty one is refused ($e)"
[ -d "$EXPORT/to2" ] && [ -f "$EXPORT/srcdir/inner" ];       ok $? "and both directories are intact"
expect EINVAL rename "$MNT/to2" "$MNT/to2/inside"; ok $? "rename of a directory into itself gives EINVAL"
expect ENOENT rename "$MNT/nonexistent" "$MNT/x";   ok $? "rename of a missing name gives ENOENT"
$T mv "$MNT/seed" "$MNT/seed" 2>/dev/null; [ -e "$EXPORT/seed" ]; ok $? "rename onto itself leaves the file"
ino=$(stat -c %i "$MNT/to2/moved"); $T mv "$MNT/to2/moved" "$MNT/moved_again"
[ "$(stat -c %i "$MNT/moved_again")" = "$ino" ];              ok $? "rename keeps the inode number"
$T mv "$MNT/moved_again" "$MNT/other"; $T rmdir "$MNT/to2"

# ---- setattr ---------------------------------------------------------------------
for m in 600 640 755 4755 2755 1777 000; do
	$T chmod $m "$MNT/seed" && [ "$(stat -c %a "$EXPORT/seed")" = "$(printf %o $((8#$m)))" ] || [ "$(stat -c %a "$EXPORT/seed")" = "$((8#$m))" ]
	ok $? "chmod $m"
done
$T chmod 644 "$MNT/seed"
$T chown 1234:5678 "$MNT/seed" && [ "$(stat -c %u:%g "$EXPORT/seed")" = 1234:5678 ] && [ "$(stat -c %u:%g "$MNT/seed")" = 1234:5678 ]; ok $? "chown uid:gid"
$T chown 0 "$MNT/seed" && [ "$(stat -c %u:%g "$EXPORT/seed")" = 0:5678 ];        ok $? "chown uid only"
$T chgrp 0 "$MNT/seed" && [ "$(stat -c %u:%g "$EXPORT/seed")" = 0:0 ];           ok $? "chgrp"
head -c 100000 /dev/urandom > "$EXPORT/trunc"
$T truncate -s 100 "$MNT/trunc" && [ "$(stat -c %s "$EXPORT/trunc")" = 100 ] && [ "$(stat -c %s "$MNT/trunc")" = 100 ]; ok $? "truncate: shrink"
$T truncate -s 1048576 "$MNT/trunc" && [ "$(stat -c %s "$EXPORT/trunc")" = 1048576 ]; ok $? "truncate: grow (sparse)"
[ "$(head -c 100 "$MNT/trunc" | sha256sum)" = "$(head -c 100 "$EXPORT/trunc" | sha256sum)" ] && [ "$(tail -c 1000 "$MNT/trunc" | tr -d '\0' | wc -c)" = 0 ]; ok $? "truncate: old data kept, new range reads as zeros"
$T truncate -s 0 "$MNT/trunc" && [ "$(stat -c %s "$EXPORT/trunc")" = 0 ];        ok $? "truncate: to zero"
$T touch -d '2001-02-03 04:05:06' "$MNT/seed"
[ "$(stat -c %Y "$EXPORT/seed")" = "$(date -d '2001-02-03 04:05:06' +%s)" ] && [ "$(stat -c %X "$EXPORT/seed")" = "$(date -d '2001-02-03 04:05:06' +%s)" ]; ok $? "utimes: explicit atime and mtime"
$T touch -m -d '2010-11-12 13:14:15.123456789' "$MNT/seed"
[ "$(stat -c %y "$EXPORT/seed" | cut -c1-29)" = "2010-11-12 13:14:15.123456789" ]; ok $? "utimes: mtime with nanoseconds, atime untouched"
[ "$(stat -c %X "$EXPORT/seed")" = "$(date -d '2001-02-03 04:05:06' +%s)" ];       ok $? "utimes: atime was not changed by the mtime-only update"
before=$(date +%s); $T touch "$MNT/seed"; after=$(stat -c %Y "$EXPORT/seed")
[ "$after" -ge "$((before - 2))" ] && [ "$after" -le "$(( $(date +%s) + 2 ))" ];    ok $? "touch (UTIME_NOW) sets the server's time"
$T chmod 640 "$MNT/seed" && $T chown 1:2 "$MNT/seed" && $T touch -d '2002-01-01' "$MNT/seed" && [ "$(stat -c '%a %u:%g' "$EXPORT/seed")" = "640 1:2" ]; ok $? "several setattr calls in a row"
same '%a %u %g %s %Y' seed;                                                    ok $? "mount and server agree on the attributes afterwards"
expect ENOENT chmod "$MNT/nonexistent";                                   ok $? "chmod of a missing name gives ENOENT"

# ---- the cache sees our own changes ----------------------------------------------
$T mkdir "$MNT/cachetest" && [ "$($T ls "$MNT" | grep -c '^cachetest$')" = 1 ]; ok $? "a new directory is listed at once"
$T rmdir "$MNT/cachetest" && [ "$($T ls "$MNT" | grep -c '^cachetest$')" = 0 ]; ok $? "a removed directory disappears at once"
$T ln -s seed "$MNT/vis" && [ -L "$MNT/vis" ] && $T unlink "$MNT/vis" && [ ! -L "$MNT/vis" ]; ok $? "a symlink appears and disappears at once"

# ---- what is still read-only until W2 --------------------------------------------
expect EROFS create "$MNT/newfile";                      ok $? "creating a regular file fails with EROFS (needs OPEN, milestone W2)"
[ ! -e "$EXPORT/newfile" ];                                   ok $? "and nothing was created on the server"
expect EROFS write "$MNT/other";                         ok $? "writing to a file fails with EROFS (milestone W2)"
[ "$(cat "$EXPORT/other")" = other ];                         ok $? "and the file is unchanged"

mountpoint -q "$MNT"; ok $? "still mounted at the end"

echo "1..$n"
exit $failed
