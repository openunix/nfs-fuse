#!/bin/bash
# POSIX ACL round trip over NFSv3 (NFS_ACL side protocol) with libnfs 8.1.0.
# Only a libnfs that has an NFS_ACL client (HAVE_RPC_NFSACL3) gives ACLs; the
# distribution's 5.0.x has none.  So this test builds the libnfs submodule
# contrib/libnfs and a private copy of nfs-fuse against it, and mounts that.
# Skipped unless the submodule is checked out (about 3 minutes to build):
#   git submodule update --init contrib/libnfs
# Also needs cmake, a configured source tree, setfacl/getfacl and an NFS server
# that serves NFSv3 and NFS_ACL (Linux nfsd does), and a file system with ACLs.

. "$(dirname "$0")/pjdfstest-common.sh"
need_submodule contrib/libnfs/CMakeLists.txt
command -v cmake >/dev/null    || skip "no cmake"
command -v make >/dev/null     || skip "no make"
command -v setfacl >/dev/null  || skip "no setfacl (acl package)"
command -v getfacl >/dev/null  || skip "no getfacl (acl package)"
command -v rpcinfo >/dev/null  || skip "no rpcinfo"
[ -x "$TOP/configure" ]        || skip "source tree is not configured (no ./configure)"
rpcinfo -t 127.0.0.1 nfs 3 >/dev/null 2>&1      || skip "the NFS server does not serve NFSv3"
rpcinfo -t 127.0.0.1 100227 3 >/dev/null 2>&1   || skip "the NFS server has no NFS_ACL v3"

# the export must support ACLs itself
setfacl -m u:daemon:r "$EXPORT" 2>/dev/null || skip "the scratch file system has no ACLs"
setfacl -b "$EXPORT"

# build libnfs from the submodule, out of tree: the submodule stays clean
PFX=$WORK/prefix
cmake -S "$TOP/contrib/libnfs" -B "$WORK/libnfs-build" -DCMAKE_INSTALL_PREFIX="$PFX" \
	-DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON >"$WORK/libnfs.log" 2>&1 &&
cmake --build "$WORK/libnfs-build" -j"$(nproc)" >>"$WORK/libnfs.log" 2>&1 &&
cmake --install "$WORK/libnfs-build" >>"$WORK/libnfs.log" 2>&1 ||
	{ tail -20 "$WORK/libnfs.log"; echo "not ok 1 - build libnfs 8.1.0"; exit 1; }
LIBDIR=$(dirname "$(find "$PFX" -name 'libnfs.so' | head -1)")

# a private copy of the source tree, without objects and submodules
SRC=$WORK/src
mkdir -p "$SRC"
( cd "$TOP" && tar cf - --exclude=.git --exclude=contrib --exclude='*.o' --exclude='*.a' \
	--exclude=.deps --exclude=autom4te.cache --exclude=config.status --exclude=config.log . ) |
	( cd "$SRC" && tar xf - ) || exit 1
( cd "$SRC" &&
	PKG_CONFIG_PATH="$LIBDIR/pkgconfig" LDFLAGS="-L$LIBDIR -Wl,-rpath,$LIBDIR" ./configure &&
	make -j"$(nproc)" ) >"$WORK/build.log" 2>&1 ||
	{ tail -20 "$WORK/build.log"; echo "not ok 1 - build nfs-fuse against libnfs 8.1.0"; exit 1; }
BIN=$SRC/fuse/nfs-fuse

n=0; failed=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed=1; fi; }

grep -q 'define HAVE_RPC_NFSACL3 1' "$SRC/include/config.h"; ok $? "built with the NFS_ACL client of libnfs"
ldd "$BIN" | grep -q "libnfs.so.* => $PFX/"; ok $? "linked with the libnfs built from the submodule"

mkdir "$EXPORT/dir"
echo data > "$EXPORT/file"
exportfs -o rw,insecure,no_root_squash,fsid=96 "127.0.0.1:$EXPORT" || skip "exportfs failed"
"$BIN" -o nfsvers=3 "127.0.0.1:$EXPORT" "$MNT"
for _ in $(seq 1 50); do mountpoint -q "$MNT" && break; sleep 0.2; done
mountpoint -q "$MNT"; ok $? "mounted over NFSv3"
mountpoint -q "$MNT" || exit 1

T="timeout 30"
# the ACL as the local file system shows it, and as the mount shows it
acl() { getfacl -cp "$1" 2>&1 | grep -v '^$'; }

$T setfacl -m u:daemon:rw,g:bin:r "$MNT/file"; ok $? "setfacl on a file"
[ "$(acl "$MNT/file")" = "$(acl "$EXPORT/file")" ]; ok $? "the mount shows the ACL the server has"
acl "$EXPORT/file" | grep -q '^user:daemon:rw-$';   ok $? "the server has user:daemon:rw-"
acl "$MNT/file" | grep -q '^group:bin:r--$';        ok $? "getfacl over the mount shows group:bin:r--"

$T setfacl -m u:daemon:r "$MNT/file"; ok $? "change an entry"
acl "$EXPORT/file" | grep -q '^user:daemon:r--$';   ok $? "the server has the changed entry"

$T setfacl -d -m u:daemon:rwx "$MNT/dir"; ok $? "set a default ACL on a directory"
acl "$EXPORT/dir" | grep -q '^default:user:daemon:rwx$'; ok $? "the server has the default ACL"
[ "$(getfacl -cp -d "$MNT/dir" 2>&1 | grep -v '^$')" = "$(getfacl -cp -d "$EXPORT/dir" 2>&1 | grep -v '^$')" ]
ok $? "the mount shows the default ACL the server has"
touch "$MNT/dir/new"
acl "$EXPORT/dir/new" | grep -q '^user:daemon:'; ok $? "a file created in it inherits the default ACL"

$T setfacl -b "$MNT/file"; ok $? "remove the ACL (setfacl -b)"
[ "$(acl "$EXPORT/file" | grep -c '^user:daemon')" = 0 ]; ok $? "the server has no extra entries left"

mountpoint -q "$MNT"; ok $? "still mounted at the end"
fusermount3 -u "$MNT" 2>/dev/null
for _ in $(seq 1 50); do pgrep -f "nfs-fuse .*$MNT" >/dev/null || break; sleep 0.2; done
! pgrep -f "nfs-fuse .*$MNT" >/dev/null; ok $? "the daemon exits after unmount"
echo "1..$n"
exit $failed
