#!/bin/bash
# "Fake" NFSv4 mount (-f) with debug output: the attributes nfs-fuse logs for
# the root of an export must equal what stat() says about the directory.
# Needs a local Linux NFS server and root (or passwordless sudo) for exportfs;
# skipped (exit 77) when they are not available.
# Run from the tests build directory (as "make check" does).

skip() { echo "SKIP: $*"; exit 77; }

nfs=nfs-fuse
path=../fuse/
[ -x "$path$nfs" ] || skip "$path$nfs is not built"
command -v exportfs >/dev/null || skip "no exportfs (nfs-utils)"
if [ "$(id -u)" = 0 ]; then SUDO=
elif command -v sudo >/dev/null && sudo -n true 2>/dev/null; then SUDO="sudo -n"
else skip "needs root or passwordless sudo"; fi
# the unit is nfs-server on RHEL and nfs-kernel-server on Debian/Ubuntu
systemctl is-active --quiet nfs-server 2>/dev/null ||
systemctl is-active --quiet nfs-kernel-server 2>/dev/null ||
	skip "no NFS server running (nfs-server / nfs-kernel-server)"

n=0; failed=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed=1; fi; }

testdir=$(pwd)/testdata
testshare=127.0.0.1:$testdir
result=result
mnt=temp_mount

cleanup() {
	$SUDO exportfs -u "$testshare" 2>/dev/null
	rm -f "$result"
	rm -rf "$testdir"
	rmdir "$mnt" 2>/dev/null
}
trap cleanup EXIT

mkdir -p "$mnt";     [ -d "$mnt" ];     ok $? "$mnt exists"
mkdir -p "$testdir"; [ -d "$testdir" ]; ok $? "$testdir exists"

cmd="$SUDO exportfs -o rw,insecure,no_root_squash,subtree_check $testshare"
$cmd; ok $? "$cmd"

touch -d '3 hours ago' -a "$testdir"
touch -d '2 hours ago' -m "$testdir"

# seconds.nanoseconds, the same form the debug output uses
atime=$(stat -c %.9X "$testdir"); ctime=$(stat -c %.9Z "$testdir"); mtime=$(stat -c %.9Y "$testdir")

cmd="$path$nfs -d -f -o nfsvers=4,debug=0xFF $testshare $mnt"
timeout 60 $cmd >"$result" 2>&1; ok $? "$cmd >$result 2>&1"

logged() { grep -m1 "nfs_fattr: $1: " "$result" | sed "s/.*nfs_fattr: $1: //"; }

satime=$(logged atime); sctime=$(logged ctime); smtime=$(logged mtime)
[ -n "$satime" ] && [ "$satime" = "$atime" ]; ok $? "atime: $satime == $atime"
[ -n "$sctime" ] && [ "$sctime" = "$ctime" ]; ok $? "ctime: $sctime == $ctime"
[ -n "$smtime" ] && [ "$smtime" = "$mtime" ]; ok $? "mtime: $smtime == $mtime"

echo "1..$n"
exit $failed
