#!/bin/bash
# "make install" and the real mount(8): mount -t nfs-fuse, an fstab entry and
# mount -a must find sbin/mount.nfs-fuse, and "make uninstall" must remove it.
#
# This changes the system (it installs into the configured prefix and edits
# /etc/fstab), so it only runs when NFS_FUSE_TEST_INSTALL=1 is set, on a
# machine that may be changed (a CI runner).  configure must have been run
# with --prefix=/usr, so that the helper lands where mount(8) looks for it.
# Skipped (exit 77) otherwise.

skip() { echo "SKIP: $*"; exit 77; }

[ "$NFS_FUSE_TEST_INSTALL" = 1 ] || skip "set NFS_FUSE_TEST_INSTALL=1 to install and mount for real"
if [ "$(id -u)" != 0 ] && command -v sudo >/dev/null && sudo -n true 2>/dev/null; then
	exec sudo -n -E "$0" "$@"
fi
[ "$(id -u)" = 0 ]            || skip "needs root"
[ -c /dev/fuse ]              || skip "no /dev/fuse"
command -v fusermount3 >/dev/null || skip "no fusermount3"
command -v exportfs >/dev/null    || skip "no exportfs (nfs-utils)"
systemctl is-active --quiet nfs-server 2>/dev/null ||
systemctl is-active --quiet nfs-kernel-server 2>/dev/null ||
	skip "no NFS server running (nfs-server / nfs-kernel-server)"

TOP=$(cd "$(dirname "$0")/.." && pwd)
[ -x "$TOP/fuse/nfs-fuse" ] || skip "nfs-fuse is not built"

export LC_ALL=C
WORK=$(mktemp -d)
EXPORT=$WORK/export
MNT=$WORK/mnt
mkdir -p "$EXPORT" "$MNT"
chmod 755 "$WORK" "$EXPORT"
echo seed > "$EXPORT/seed"
cp /etc/fstab "$WORK/fstab.orig"

n=0; failed=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed=1; fi; }

cleanup() {
	umount "$MNT" 2>/dev/null || fusermount3 -u "$MNT" 2>/dev/null
	cp "$WORK/fstab.orig" /etc/fstab
	exportfs -u "127.0.0.1:$EXPORT" 2>/dev/null
	make -C "$TOP" uninstall >/dev/null 2>&1
	rm -rf "$WORK"
}
trap cleanup EXIT

wait_mount() { for _ in $(seq 1 50); do mountpoint -q "$MNT" && return 0; sleep 0.2; done; return 1; }
wait_umount() { umount "$MNT" 2>/dev/null; for _ in $(seq 1 50); do mountpoint -q "$MNT" || return 0; sleep 0.2; done; return 1; }

exportfs -o rw,insecure,no_root_squash,fsid=82 "127.0.0.1:$EXPORT" || skip "exportfs failed"

make -C "$TOP" install >"$WORK/install.log" 2>&1;  ok $? "make install"
HELPER=$(command -v mount.nfs-fuse)
[ -n "$HELPER" ] && [ "$(readlink -f "$HELPER")" = "$(readlink -f "$(command -v nfs-fuse)")" ]
ok $? "mount.nfs-fuse is on the path and is nfs-fuse (${HELPER:-none})"
for d in /sbin /usr/sbin; do [ -e "$d/mount.nfs-fuse" ] && found=1; done
[ "$found" = 1 ];                              ok $? "the helper is in a directory mount(8) searches"

mount -t nfs-fuse -o nfsvers=4 "127.0.0.1:$EXPORT" "$MNT"
wait_mount;                                    ok $? "mount -t nfs-fuse"
[ "$(cat "$MNT/seed" 2>/dev/null)" = seed ];   ok $? "the mount shows the export"
wait_umount;                                   ok $? "umount"

echo "127.0.0.1:$EXPORT $MNT nfs-fuse nfsvers=4,defaults,_netdev,noauto 0 0" >> /etc/fstab
mount "$MNT"
wait_mount;                                    ok $? "mount with an fstab entry (defaults,_netdev,noauto)"
[ "$(cat "$MNT/seed" 2>/dev/null)" = seed ];   ok $? "the fstab mount shows the export"
wait_umount;                                   ok $? "umount of the fstab mount"

cp "$WORK/fstab.orig" /etc/fstab
echo "127.0.0.1:$EXPORT $MNT nfs-fuse nfsvers=4,defaults,_netdev 0 0" >> /etc/fstab
mount -a -t nfs-fuse
wait_mount;                                    ok $? "mount -a -t nfs-fuse"
wait_umount;                                   ok $? "umount after mount -a"
cp "$WORK/fstab.orig" /etc/fstab

make -C "$TOP" uninstall >"$WORK/uninstall.log" 2>&1;  ok $? "make uninstall"
[ -z "$(command -v mount.nfs-fuse)" ] && [ -z "$(command -v nfs-fuse)" ]
ok $? "the helper and the program are gone"
mount -t nfs-fuse -o nfsvers=4 "127.0.0.1:$EXPORT" "$MNT" 2>/dev/null
[ $? != 0 ] && ! mountpoint -q "$MNT";         ok $? "mount -t nfs-fuse fails after uninstall"

exit $failed
