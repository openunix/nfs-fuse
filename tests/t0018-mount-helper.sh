#!/bin/bash
# nfs-fuse called the way mount(8) calls a mount helper (mount -t nfs-fuse):
# "mount.nfs-fuse spec dir [-svn] -o options".  The options that only mount(8)
# knows (defaults, _netdev, user, ...) and -n/-s/-v must be accepted, and the
# installed symlink mount.nfs-fuse must be created by "make install".
#
# Same requirements as t0012; skipped (exit 77) when they are not met.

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
mkdir -p "$EXPORT" "$MNT" "$WORK/sbin"
chmod 755 "$WORK" "$EXPORT"
ln -s "$BIN" "$WORK/sbin/mount.nfs-fuse"
HELPER=$WORK/sbin/mount.nfs-fuse

cleanup() {
	fusermount3 -u "$MNT" 2>/dev/null || umount -l "$MNT" 2>/dev/null
	exportfs -u "127.0.0.1:$EXPORT" 2>/dev/null
	rm -rf "$WORK"
}
trap cleanup EXIT

echo seed > "$EXPORT/seed"
exportfs -o rw,insecure,no_root_squash,fsid=81 "127.0.0.1:$EXPORT" || skip "exportfs failed"

n=0; failed=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed=1; fi; }

wait_mount() { for _ in $(seq 1 50); do mountpoint -q "$MNT" && return 0; sleep 0.2; done; return 1; }
unmount() { fusermount3 -u "$MNT"; for _ in $(seq 1 50); do mountpoint -q "$MNT" || return 0; sleep 0.2; done; return 1; }

# the argument order mount(8) uses: spec dir, then flags and -o
"$HELPER" "127.0.0.1:$EXPORT" "$MNT" -n -s -v -o rw,nfsvers=4,defaults,_netdev,nofail,user,noauto,comment=x-test
wait_mount;                                   ok $? "mount with -n -s -v and mount(8) options"
[ "$(cat "$MNT/seed" 2>/dev/null)" = seed ];  ok $? "the mount shows the export"
unmount;                                      ok $? "unmount"

# -o ro still means read-only
"$HELPER" "127.0.0.1:$EXPORT" "$MNT" -n -o ro,nfsvers=4,relatime,nodiratime
wait_mount;                                   ok $? "mount ro with relatime,nodiratime"
touch "$MNT/new" 2>/dev/null; [ $? != 0 ];    ok $? "read-only mount refuses a write"
unmount;                                      ok $? "unmount again"

# an option that nobody knows is still an error
"$HELPER" "127.0.0.1:$EXPORT" "$MNT" -o nfsvers=4,no_such_option 2>/dev/null
[ $? != 0 ] && ! mountpoint -q "$MNT";        ok $? "an unknown option is rejected"

# make install puts the helper next to the other system binaries
D=$WORK/dest
make -C "$(dirname "$BIN")" install-exec-hook DESTDIR="$D" bindir=/usr/bin sbindir=/sbin >/dev/null 2>&1
[ "$(readlink "$D/sbin/mount.nfs-fuse")" = /usr/bin/nfs-fuse ]; ok $? "install creates sbin/mount.nfs-fuse -> bin/nfs-fuse"

exit $failed
