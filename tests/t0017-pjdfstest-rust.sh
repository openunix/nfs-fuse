#!/bin/bash
# The Rust pjdfstest (contrib/pjdfstest-rust) on an NFSv4 mount of nfs-fuse.
# Skipped unless that submodule is checked out.  About 2 minutes plus the build.
#
# Needs cargo, and two existing users (nobody and daemon) to switch to.

. "$(dirname "$0")/pjdfstest-common.sh"
need_submodule contrib/pjdfstest-rust/rust/Cargo.toml
command -v cargo >/dev/null || skip "no cargo"
getent passwd nobody >/dev/null && getent passwd daemon >/dev/null || skip "needs the users nobody and daemon"
getent group nobody >/dev/null && getent group daemon >/dev/null || skip "needs the groups nobody and daemon"

# build outside the submodule so that it stays clean
export CARGO_TARGET_DIR=$WORK/target
( cd "$TOP/contrib/pjdfstest-rust/rust" && cargo build --release ) >"$WORK/build.log" 2>&1 ||
	{ tail -20 "$WORK/build.log"; echo "not ok 1 - build pjdfstest"; exit 1; }

SECOND=
[ -d /dev/shm ] && SECOND=$(mktemp -d /dev/shm/pjd2.XXXXXX) && EXTRA_CLEAN=$SECOND
cat >"$WORK/conf.toml" <<'T'
[features]
posix_fallocate = {}
utimensat = {}
utime_now = {}
rename_ctime = {}

[settings]
naptime = 0.001
allow_remount = false

[dummy_auth]
entries = [
  ["nobody", "nobody"],
  ["daemon", "daemon"],
]
T

mount_nfs4 93
mkdir "$MNT/rs"
"$CARGO_TARGET_DIR/release/pjdfstest" -c "$WORK/conf.toml" -p "$MNT/rs" ${SECOND:+-s "$SECOND"} >"$WORK/run.log" 2>&1
tail -3 "$WORK/run.log"
grep -E "FAILED" -A2 "$WORK/run.log" | head -40

n=0; failed_any=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed_any=1; fi; }
# over NFSv3 (t0033) the year 2038 test sets a time after 2106: NFSv3 time
# stamps are unsigned 32 bit seconds
failed=$(awk '/ FAILED$/ {print $1}' "$WORK/run.log")
[ "${NFS_FUSE_TEST_NFSVERS:-4}" = 3 ] && failed=$(echo "$failed" | grep -v '^utimensat::y2038$')
grep -q '^Summary: ' "$WORK/run.log" && [ -z "$failed" ];  ok $? "no failed test${failed:+: $(echo $failed)} ($(grep '^Summary' "$WORK/run.log"))"
mountpoint -q "$MNT";                              ok $? "still mounted at the end"
fusermount3 -u "$MNT" 2>/dev/null
for _ in $(seq 1 50); do pgrep -f "nfs-fuse .*$MNT" >/dev/null || break; sleep 0.2; done
! pgrep -f "nfs-fuse .*$MNT" >/dev/null;           ok $? "the daemon exits after unmount"
echo "1..$n"
exit $failed_any
