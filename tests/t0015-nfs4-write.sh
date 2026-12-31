#!/bin/bash
# NFSv4 regular files through nfs-fuse (write milestone W2): OPEN state.
# Create, write, read back, append, truncate, O_EXCL, several opens of one
# file, rename and unlink of an open file, large writes, and a tree copy.  Every
# change is checked against the export on the server side.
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

echo seed > "$EXPORT/seed"

exportfs -o rw,insecure,no_root_squash,fsid=81 "127.0.0.1:$EXPORT" || skip "exportfs failed"
"$BIN" -o nfsvers=4,allow_other,default_permissions "127.0.0.1:$EXPORT" "$MNT"
for _ in $(seq 1 50); do mountpoint -q "$MNT" && break; sleep 0.2; done

n=0; failed=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed=1; fi; }
T="timeout 60"
command -v python3 >/dev/null || skip "needs python3 (checks errno values)"
# run python code; print its errno name or OK
py() { PYCODE=$1 timeout 60 python3 -I -c "
import os, sys, errno
try:
    exec(os.environ['PYCODE'])
except OSError as e:
    print(errno.errorcode.get(e.errno, e.errno)); sys.exit(0)
print('OK')
" "$2" "$3"; }
M=$MNT; E=$EXPORT
mountpoint -q "$M"; ok $? "mounted over NFSv4"

# ---- create and write ------------------------------------------------------------
echo hello > "$M/f1"; [ "$(cat "$E/f1")" = hello ] && [ "$(cat "$M/f1")" = hello ]; ok $? "create + write + read back, both sides agree"
[ "$(stat -c %s "$M/f1")" = 6 ] && [ "$(stat -c %s "$E/f1")" = 6 ];            ok $? "size is updated at once"
echo more >> "$M/f1"; [ "$(cat "$E/f1")" = "$(printf 'hello\nmore')" ];       ok $? "append"
$T sh -c ": > \"$M/f1\"" && [ "$(stat -c %s "$E/f1")" = 0 ];                  ok $? "O_TRUNC empties the file"
( umask 077; : > "$M/priv" ); [ "$(stat -c %a "$E/priv")" = 600 ];            ok $? "create honours the mode and the umask"
[ "$(stat -c %u:%g "$E/priv")" = "$(id -u):$(id -g)" ];                       ok $? "owner of a new file is the caller"
r=$(py 'os.close(os.open(sys.argv[1], os.O_CREAT|os.O_EXCL|os.O_WRONLY, 0o644))' "$M/f1"); [ "$r" = EEXIST ]; ok $? "O_EXCL on an existing file: EEXIST ($r)"
r=$(py 'os.close(os.open(sys.argv[1], os.O_CREAT|os.O_EXCL|os.O_WRONLY, 0o644))' "$M/f2"); [ "$r" = OK ] && [ -f "$E/f2" ]; ok $? "O_EXCL on a new name creates it"
r=$(py 'os.close(os.open(sys.argv[1], os.O_WRONLY))' "$M/nonexistent"); [ "$r" = ENOENT ]; ok $? "open of a missing file: ENOENT ($r)"
r=$(py 'os.open(sys.argv[1], os.O_WRONLY)' "$M"); [ "$r" = EISDIR ];          ok $? "open of a directory for writing: EISDIR ($r)"
r=$(py 'os.close(os.open(sys.argv[1], os.O_CREAT|os.O_WRONLY, 0o644))' "$M/nodir/x"); [ "$r" = ENOENT ]; ok $? "create below a missing directory: ENOENT ($r)"
mknod_out=$(py 'os.mknod(sys.argv[1], 0o100644)' "$M/mk"); [ "$mknod_out" = OK ] && [ -f "$E/mk" ]; ok $? "mknod of a regular file"

# ---- data integrity --------------------------------------------------------------
head -c 3000000 /dev/urandom > "$WORK/big"
$T cp "$WORK/big" "$M/big" && cmp "$WORK/big" "$E/big" && cmp "$WORK/big" "$M/big"; ok $? "3 MB file: copy in, identical on both sides"
head -c 100 /dev/zero > "$M/small"; [ "$(stat -c %s "$E/small")" = 100 ];       ok $? "small write"
printf 'abc' | dd of="$M/big" bs=1 seek=1000000 conv=notrunc 2>/dev/null
printf 'abc' | dd of="$WORK/big" bs=1 seek=1000000 conv=notrunc 2>/dev/null
cmp "$WORK/big" "$E/big" && [ "$(stat -c %s "$E/big")" = 3000000 ];             ok $? "overwrite in the middle, size unchanged"
dd if=/dev/zero of="$M/sparse" bs=1 count=1 seek=10000000 2>/dev/null; [ "$(stat -c %s "$E/sparse")" = 10000001 ] && [ "$(head -c 1000 "$M/sparse" | tr -d '\0' | wc -c)" = 0 ]; ok $? "write past the end leaves a hole of zeros"
dd if=/dev/urandom of="$WORK/odd" bs=4099 count=300 2>/dev/null
$T dd if="$WORK/odd" of="$M/odd" bs=4099 2>/dev/null; cmp "$WORK/odd" "$E/odd"; ok $? "unaligned writes (4099 byte blocks)"
$T dd if="$M/odd" of="$WORK/odd.back" bs=7777 2>/dev/null; cmp "$WORK/odd" "$WORK/odd.back"; ok $? "unaligned reads"

# ---- several opens, modes --------------------------------------------------------
: > "$M/multi"
r=$(py '
fd1 = os.open(sys.argv[1], os.O_RDWR)
fd2 = os.open(sys.argv[1], os.O_RDONLY)
fd3 = os.open(sys.argv[1], os.O_WRONLY)
os.pwrite(fd1, b"AAAA", 0)
os.pwrite(fd3, b"BB", 2)
assert os.pread(fd2, 4, 0) == b"AABB", os.pread(fd2, 4, 0)
os.close(fd2); os.close(fd1)
os.pwrite(fd3, b"C", 3)
os.close(fd3)
' "$M/multi"); [ "$r" = OK ] && [ "$(cat "$E/multi")" = AABC ]; ok $? "three opens of one file (RDWR, RDONLY, WRONLY) share the data"
r=$(py 'fd = os.open(sys.argv[1], os.O_RDONLY); os.write(fd, b"x")' "$M/multi"); [ "$r" = EBADF ]; ok $? "write on a read-only descriptor: EBADF ($r)"
r=$(py 'fd = os.open(sys.argv[1], os.O_WRONLY); os.read(fd, 1)' "$M/multi"); [ "$r" = EBADF ]; ok $? "read on a write-only descriptor: EBADF ($r)"
r=$(py '
fd = os.open(sys.argv[1], os.O_RDWR | os.O_APPEND)
os.write(fd, b"1"); os.write(fd, b"2")
os.close(fd)' "$M/multi"); [ "$(cat "$E/multi")" = AABC12 ]; ok $? "O_APPEND"
for i in $(seq 1 100); do : > "$M/many$i"; done; [ "$(ls "$E" | grep -c '^many')" = 100 ]; ok $? "100 files created in a row"
r=$(py '
fds = [os.open(sys.argv[1] + "/many%d" % i, os.O_RDWR) for i in range(1, 101)]
for i, fd in enumerate(fds): os.write(fd, b"%d" % i)
for fd in fds: os.close(fd)' "$M"); [ "$r" = OK ] && [ "$(cat "$E/many77")" = 76 ]; ok $? "100 files open at once"

# ---- an open file and the namespace ----------------------------------------------
r=$(py '
fd = os.open(sys.argv[1] + "/ren", os.O_CREAT | os.O_RDWR, 0o644)
os.write(fd, b"before")
os.rename(sys.argv[1] + "/ren", sys.argv[1] + "/ren2")
os.write(fd, b"+after")
os.close(fd)' "$M"); [ "$r" = OK ] && [ "$(cat "$E/ren2")" = "before+after" ]; ok $? "rename of an open file: later writes still reach it"
r=$(py '
fd = os.open(sys.argv[1] + "/ren2", os.O_RDWR)
os.rename(sys.argv[1] + "/ren2", sys.argv[1] + "/ren3")
os.write(fd, b"!")
os.close(fd)
fd = os.open(sys.argv[1] + "/ren3", os.O_RDONLY)
assert os.read(fd, 100) == b"!efore+after"
' "$M"); [ "$r" = OK ]; ok $? "open, rename, write, reopen under the new name"
r=$(py '
fd = os.open(sys.argv[1] + "/gone", os.O_CREAT | os.O_RDWR, 0o644)
os.write(fd, b"x")
os.unlink(sys.argv[1] + "/gone")
os.write(fd, b"y")
os.close(fd)' "$M"); [ "$r" = OK ] || [ "$r" = ESTALE ] || [ "$r" = ENOENT ]; ok $? "unlink of an open file does not hang or crash ($r)"
[ ! -e "$E/gone" ] && [ ! -e "$M/gone" ];                                      ok $? "and the name is gone"
echo one > "$M/swap"; r=$(py '
fd = os.open(sys.argv[1] + "/swap", os.O_RDONLY)
os.rename(sys.argv[1] + "/swap", sys.argv[1] + "/swap_old")
open(sys.argv[1] + "/swap", "w").write("two")
os.close(fd)' "$M"); [ "$r" = OK ] && [ "$(cat "$E/swap")" = two ] && [ "$(cat "$E/swap_old")" = one ]; ok $? "a new file under an old name does not confuse the old one"
echo link > "$M/orig"; ln "$M/orig" "$M/orig2"; echo X >> "$M/orig2"; [ "$(cat "$E/orig")" = "$(printf 'link\nX')" ]; ok $? "write through a hard link"
ln -s orig "$M/sl"; echo Y >> "$M/sl"; [ "$(cat "$E/orig")" = "$(printf 'link\nX\nY')" ]; ok $? "write through a symlink"

# ---- fsync, ftruncate, permissions -------------------------------------------------
r=$(py '
fd = os.open(sys.argv[1] + "/sy", os.O_CREAT | os.O_RDWR, 0o644)
os.write(fd, b"data"); os.fsync(fd); os.fdatasync(fd)
os.ftruncate(fd, 2)
os.close(fd)' "$M"); [ "$r" = OK ] && [ "$(cat "$E/sy")" = da ]; ok $? "fsync, fdatasync and ftruncate on an open file"
echo ro > "$M/ro"; chmod 444 "$M/ro"
r=$(py 'os.open(sys.argv[1], os.O_WRONLY)' "$M/ro"); [ "$r" = OK ]; ok $? "root may open a 0444 file for writing ($r)"
if id nobody >/dev/null 2>&1 && command -v setpriv >/dev/null; then
	chmod 755 "$M"
	r=$(setpriv --reuid=65534 --regid=65534 --clear-groups python3 -I -c "
import os, errno
try: os.open('$M/ro', os.O_WRONLY)
except OSError as e: print(errno.errorcode[e.errno])
else: print('OK')" 2>&1)
	[ "$r" = EACCES ]; ok $? "an unprivileged user cannot open a 0444 file for writing ($r)"
fi

# ---- unlink and recreate -----------------------------------------------------------
rm -f "$M/f2"; echo again > "$M/f2"; [ "$(cat "$E/f2")" = again ];             ok $? "unlink, then create the same name"
$T rm -f "$M"/many*; [ "$(ls "$E" | grep -c '^many')" = 0 ];                   ok $? "rm of 100 files"

# ---- the server really holds OPEN state (not just the anonymous stateid) -----------
# Linux nfsd lists the open files of each client in /proc/fs/nfsd/clients/*/states.
if ls /proc/fs/nfsd/clients/*/states >/dev/null 2>&1; then
	st() { cat /proc/fs/nfsd/clients/*/states 2>/dev/null; }
	echo data > "$E/statefile"	# made on the server: the mount finds it by lookup
	ls "$M" >/dev/null
	r=$(py '
fd = os.open(sys.argv[1] + "/statefile", os.O_RDWR)
os.system("cat /proc/fs/nfsd/clients/*/states > " + sys.argv[2])
os.close(fd)' "$M" "$WORK/states.during")
	grep -q 'type: open, access: rw.*filename: "[^"]*statefile".*owner: "nfs-fuse-owner/' "$WORK/states.during"; ok $? "a looked-up file is opened with real OPEN state (nfsd lists it)"
	st | grep -q 'statefile'; [ $? != 0 ];                                    ok $? "and the state is gone after close"
	r=$(py '
fd = os.open(sys.argv[1] + "/statenew", os.O_CREAT | os.O_RDWR, 0o644)
os.system("cat /proc/fs/nfsd/clients/*/states > " + sys.argv[2])
os.close(fd)' "$M" "$WORK/states.new")
	grep -q 'type: open, access: rw.*filename: "[^"]*statenew"' "$WORK/states.new"; ok $? "a created file is opened with real OPEN state"
	r=$(py '
a = os.open(sys.argv[1] + "/statefile", os.O_RDONLY)
b = os.open(sys.argv[1] + "/statefile", os.O_WRONLY)
os.close(a)
os.system("cat /proc/fs/nfsd/clients/*/states > " + sys.argv[2])
os.write(b, b"z"); os.close(b)' "$M" "$WORK/states.two")
	[ "$r" = OK ] && grep -q 'filename: "[^"]*statefile"' "$WORK/states.two"; ok $? "closing one of two opens keeps the file's state until the last close"
	st | grep -q 'statefile'; [ $? != 0 ];                                    ok $? "and the last close removes it"
	: > "$M/stren"; ls "$M" >/dev/null; mv "$M/stren" "$M/stren2"
	r=$(py 'fd = os.open(sys.argv[1] + "/stren2", os.O_RDWR); os.write(fd, b"w"); os.close(fd)' "$M")
	[ "$r" = OK ] && [ "$(cat "$E/stren2")" = w ];                             ok $? "open after a rename (stale remembered name) still works"
else
	echo "ok - (skipped: no /proc/fs/nfsd/clients on this server)"
fi

# ---- owners of new objects, and hard links (found by pjdfstest) ------------------------
# Every request goes to the server with one credential, so the client must set
# the owner of what a user creates.  Needs a user to switch to.
if id nobody >/dev/null 2>&1 && command -v setpriv >/dev/null; then
	chmod 777 "$M"
	as_nobody() { setpriv --reuid=65534 --regid=65534 --clear-groups "$@"; }
	as_nobody sh -c "cd '$M' && : > o_file && mkdir o_dir && ln -s o_file o_sym && mkfifo o_fifo && python3 -I -c \"import os; os.mknod('o_reg', 0o100644)\""
	[ "$(stat -c %u:%g "$E/o_file" "$E/o_dir" "$E/o_sym" "$E/o_fifo" "$E/o_reg" | sort -u)" = 65534:65534 ]; ok $? "file, directory, symlink, fifo and mknod'ed file belong to the creating user"
	[ "$(stat -c %u:%g "$M/o_file")" = 65534:65534 ];                         ok $? "and the mount shows the same owner"
	as_nobody sh -c "echo mine >> '$M/o_file'" && [ "$(cat "$E/o_file")" = mine ]; ok $? "the owner can write its file"
	as_nobody chmod 600 "$M/o_file" && [ "$(stat -c %a "$E/o_file")" = 600 ];   ok $? "the owner can chmod its file"
	as_nobody ln "$M/o_file" "$M/o_hard" && [ "$(stat -c %h "$E/o_file")" = 2 ]; ok $? "a user can hard-link its own file (protected_hardlinks)"
else
	echo "ok - (skipped: needs setpriv and the nobody user)"
fi
# A hard link replies with an entry, which the kernel counts as a lookup; forgetting it
# used to trip an assertion and kill the mount.
echo hl > "$M/hl_a"; ln "$M/hl_a" "$M/hl_b"; ln "$M/hl_a" "$M/hl_c"
rm -f "$M/hl_a" "$M/hl_b"; [ "$(cat "$M/hl_c")" = hl ] && [ "$(stat -c %h "$M/hl_c")" = 1 ]; ok $? "hard links created and removed"
echo 2 > /proc/sys/vm/drop_caches 2>/dev/null; sleep 1; mountpoint -q "$M" && [ "$(cat "$M/hl_c")" = hl ]; ok $? "the mount survives the kernel forgetting those inodes"

# ---- a whole tree ------------------------------------------------------------------
SRC=$(cd "$(dirname "$0")/.." && pwd)
mkdir "$WORK/tree"; ( cd "$SRC" && tar cf - --exclude=.git --exclude='*.o' --exclude='*.lo' --exclude=autom4te.cache . 2>/dev/null ) | ( cd "$WORK/tree" && tar xf - )
$T cp -a "$WORK/tree" "$M/tree"; ok $? "copy a source tree into the mount"
diff -r "$WORK/tree" "$E/tree" >/dev/null 2>&1;                                ok $? "the server's copy is identical"
diff -r "$WORK/tree" "$M/tree" >/dev/null 2>&1;                                ok $? "reading it back through the mount is identical"
$T rm -rf "$M/tree" && [ ! -e "$E/tree" ];                                      ok $? "rm -rf of the tree"

mountpoint -q "$M"; ok $? "still mounted at the end"

# The daemon must go away when the file system is unmounted (a doubled FUSE reply
# once left it deadlocked in libfuse, ignoring SIGTERM).
fusermount3 -u "$M" 2>/dev/null
for _ in $(seq 1 50); do pgrep -f "nfs-fuse .*$M" >/dev/null || break; sleep 0.2; done
if pgrep -f "nfs-fuse .*$M" >/dev/null; then pkill -9 -f "nfs-fuse .*$M"; ok 1 "the daemon exits after unmount"; else ok 0 "the daemon exits after unmount"; fi
echo "1..$n"
exit $failed
