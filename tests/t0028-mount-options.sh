#!/bin/bash
# Mount options given with -o: the NFS options of nfs(5) reach the NFS mount
# code (they used to be refused by libfuse with "unknown option"), libfuse's
# own and those of mount(8) still work, for NFSv3 and NFSv4.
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

um() {
	mountpoint -q "$MNT" || return 0
	fusermount3 -u "$MNT" 2>/dev/null || umount -l "$MNT" 2>/dev/null
	for _ in $(seq 1 25); do mountpoint -q "$MNT" || return 0; sleep 0.2; done
	return 1
}
cleanup() { um; exportfs -u "127.0.0.1:$EXPORT" 2>/dev/null; rm -rf "$WORK"; }
trap cleanup EXIT

n=0; failed=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed=1; fi; }

# mnt OPTIONS [extra args]: mount, wait; fails if it does not mount
mnt() {
	local o=$1; shift
	"$BIN" "$@" -o "$o" "127.0.0.1:$EXPORT" "$MNT" 2>"$WORK/err" || return 1
	for _ in $(seq 1 50); do mountpoint -q "$MNT" && return 0; sleep 0.2; done
	return 1
}

round() {
	local v=$1 fsid=$2 o
	echo "# NFSv$v"
	if [ "$v" = 3 ]; then
		command -v rpcinfo >/dev/null && rpcinfo -t 127.0.0.1 mountd 3 >/dev/null 2>&1 || { echo "ok - (skipped NFSv3: no mountd v3)"; return; }
	fi
	command rm -rf "$EXPORT"; mkdir -p "$EXPORT"
	head -c 300000 /dev/urandom > "$EXPORT/big"
	echo one > "$EXPORT/f"
	exportfs -o rw,insecure,no_root_squash,fsid="$fsid" "127.0.0.1:$EXPORT" || skip "exportfs failed"

	# options that must be accepted
	for o in rsize=4096,wsize=4096 timeo=600,retrans=2 soft,tcp hard,intr \
		 noac,cto,nolock actimeo=5 acregmin=1,acregmax=2,acdirmin=3,acdirmax=4 \
		 proto=tcp,port=2049 ro noatime user,_netdev,defaults \
		 allow_other,default_permissions; do
		mnt "nfsvers=$v,$o"; ok $? "v$v: -o $o"
		um
	done
	mnt "nfsvers=$v" -n; ok $? "v$v: -n"
	um

	# refused, with a message that names it
	mnt "nfsvers=$v,proto=udp"; [ $? != 0 ] && grep -q udp "$WORK/err"
	ok $? "v$v: proto=udp is refused"
	um
	mnt "nfsvers=$v,nosuchoption=1"; [ $? != 0 ]
	ok $? "v$v: an unknown option is refused"
	um

	# rsize and wsize: the data still arrives and is stored right
	mnt "nfsvers=$v,rsize=4096,wsize=4096"
	cmp "$EXPORT/big" "$MNT/big";                   ok $? "v$v: read with rsize=4096"
	head -c 200000 /dev/urandom > "$WORK/w"
	cp "$WORK/w" "$MNT/out" && sync
	cmp "$WORK/w" "$EXPORT/out";                    ok $? "v$v: written with wsize=4096"
	um

	# ro
	mnt "nfsvers=$v,ro"
	! touch "$MNT/new" 2>/dev/null;                 ok $? "v$v: ro refuses a write"
	um

	# actimeo: the size the kernel last saw is kept that long
	mnt "nfsvers=$v,actimeo=60"
	[ "$(stat -c %s "$MNT/f")" = 4 ]
	echo 'one more' >> "$EXPORT/f"
	sleep 2
	[ "$(stat -c %s "$MNT/f")" = 4 ];               ok $? "v$v: actimeo=60 keeps the attributes"
	um
	mnt "nfsvers=$v,actimeo=1"
	stat -c %s "$MNT/f" >/dev/null
	echo 'and more' >> "$EXPORT/f"
	sleep 2
	[ "$(stat -c %s "$MNT/f")" = "$(stat -c %s "$EXPORT/f")" ];              ok $? "v$v: actimeo=1 sees the change after 2 s"
	um
}

round 3 95
round 4 96
exit $failed
