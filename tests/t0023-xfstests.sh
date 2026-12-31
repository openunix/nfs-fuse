#!/bin/bash
# xfstests (contrib/xfstests) on NFSv4 mounts of nfs-fuse: a list of generic
# tests that pass and finish quickly (about 4 minutes in all).
# Skipped unless the submodule is checked out and xfstests builds.
#
# Set XFSTESTS_ARGS to run something else, e.g. XFSTESTS_ARGS="-g quick"
# (25 minutes); the failures listed in tests/xfstests.expected-failures (issue
# #33) are not counted.  NFS_FUSE_TEST_NFSVERS=3 runs it over NFSv3.

. "$(dirname "$0")/pjdfstest-common.sh"
need_submodule contrib/xfstests/check
command -v make >/dev/null || skip "no make"

TESTS="generic/002 generic/005 generic/023 generic/029 generic/030
	generic/035 generic/080 generic/087 generic/088 generic/095
	generic/098 generic/123 generic/126 generic/128 generic/131
	generic/135 generic/141 generic/169 generic/193 generic/198
	generic/207 generic/210 generic/212 generic/221 generic/236
	generic/245 generic/246 generic/248 generic/249 generic/257
	generic/258 generic/308 generic/309 generic/314 generic/317
	generic/355 generic/360 generic/362 generic/378 generic/393
	generic/394 generic/401 generic/406 generic/412 generic/423
	generic/426 generic/428 generic/430 generic/431 generic/432
	generic/433 generic/437 generic/443 generic/448 generic/451
	generic/465 generic/467 generic/490 generic/519 generic/525
	generic/532 generic/564 generic/565 generic/591 generic/597
	generic/598 generic/609 generic/632 generic/634 generic/637
	generic/638 generic/639 generic/647 generic/678 generic/680
	generic/696 generic/706 generic/708 generic/729 generic/755
	generic/763"
ARGS=${XFSTESTS_ARGS:-$TESTS}

# build a private copy: the submodule itself stays clean
SRC=$WORK/xfstests
mkdir -p "$SRC" && ( cd "$TOP/contrib/xfstests" && tar cf - --exclude=.git . ) | ( cd "$SRC" && tar xf - ) || exit 1
( cd "$SRC" && make -j"$(nproc)" ) >"$WORK/build.log" 2>&1 ||
	{ tail -20 "$WORK/build.log"; skip "xfstests does not build here (missing development packages?)"; }

# two exports: the test and the scratch file system
TEST_EXP=$WORK/test-export; SCR_EXP=$WORK/scratch-export
TEST_MNT=$WORK/test-mnt;    SCR_MNT=$WORK/scratch-mnt
mkdir -p "$TEST_EXP" "$SCR_EXP" "$TEST_MNT" "$SCR_MNT"
chmod 755 "$TEST_EXP" "$SCR_EXP"
exportfs -o rw,insecure,no_root_squash,fsid=93 "127.0.0.1:$TEST_EXP" &&
exportfs -o rw,insecure,no_root_squash,fsid=94 "127.0.0.1:$SCR_EXP" || skip "exportfs failed"
cleanup_x() {
	cd /
	for m in "$TEST_MNT" "$SCR_MNT"; do
		fusermount3 -u "$m" 2>/dev/null || umount -l "$m" 2>/dev/null
		pkill -9 -f "nfs-fuse .*$m" 2>/dev/null
	done
	exportfs -u "127.0.0.1:$TEST_EXP" 2>/dev/null
	exportfs -u "127.0.0.1:$SCR_EXP" 2>/dev/null
	cleanup
}
trap cleanup_x EXIT

# xfstests mounts a FUSE file system with "mount -t fuse.<subtype>": run the built
# binary for that (nothing is installed); everything else goes to the real mount.
mkdir "$WORK/bin"
cat >"$WORK/bin/mount" <<W
#!/bin/bash
real=$(command -v mount)
type=; opts=; pos=()
while [ \$# -gt 0 ]; do
	case "\$1" in
	-t) type=\$2; shift 2 ;;
	-o) opts=\$2; shift 2 ;;
	-o*) opts=\${1#-o}; shift ;;
	*) pos+=("\$1"); shift ;;
	esac
done
case ",\$opts," in *,remount,*) type= ;; esac   # the kernel does a remount
if [ "\$type" = fuse.nfs-fuse ]; then
	exec "$BIN" -o "nfsvers=${NFS_FUSE_TEST_NFSVERS:-4},fsname=\${pos[0]}\${opts:+,\$opts}" "\${pos[@]}"
fi
args=()
[ -n "\$type" ] && args+=(-t "\$type")
[ -n "\$opts" ] && args+=(-o "\$opts")
exec "\$real" "\${args[@]}" "\${pos[@]}"
W
chmod +x "$WORK/bin/mount"

cat >"$WORK/local.config" <<C
export TEST_DEV=127.0.0.1:$TEST_EXP
export TEST_DIR=$TEST_MNT
export SCRATCH_DEV=127.0.0.1:$SCR_EXP
export SCRATCH_MNT=$SCR_MNT
export FSTYP=fuse
export FUSE_SUBTYP=.nfs-fuse
export MOUNT_OPTIONS="-o allow_other,default_permissions"
export TEST_FS_MOUNT_OPTS="-o allow_other,default_permissions"
C

cd "$SRC" || exit 1
PATH=$WORK/bin:$PATH HOST_OPTIONS=$WORK/local.config RESULT_BASE=$WORK/results \
	./check $ARGS >"$WORK/check.log" 2>&1
tail -8 "$WORK/check.log"

n=0; failed_any=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed_any=1; fi; }
grep -q '^Ran: ' "$WORK/check.log";                 ok $? "xfstests ran to the end"
failures=$(sed -n 's/^Failures: //p' "$WORK/check.log")
unexpected=$(for t in $failures; do grep -qx "$t" "$TESTDIR/xfstests.expected-failures" || echo "$t"; done)
[ -z "$unexpected" ];                              ok $? "no unexpected failures${unexpected:+: $(echo $unexpected)}"
echo "1..$n"
exit $failed_any
