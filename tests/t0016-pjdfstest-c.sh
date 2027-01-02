#!/bin/bash
# The C pjdfstest (contrib/pjdfstest-c) on an NFSv4 mount of nfs-fuse.
# Skipped unless that submodule is checked out.  About 4 minutes.
#
# The failures tolerated are symlink/03: it needs a 4095 byte symlink target,
# which some server file systems (XFS: about 1 KB) refuse by themselves; and,
# over NFSv3 (NFS_FUSE_TEST_NFSVERS=3, t0032), utimensat/09: it sets a time
# after 2106 and NFSv3 time stamps are unsigned 32 bit seconds.

. "$(dirname "$0")/pjdfstest-common.sh"
need_submodule contrib/pjdfstest-c/pjdfstest.c
command -v prove >/dev/null    || skip "no prove (perl Test::Harness)"
command -v autoreconf >/dev/null || skip "no autoreconf"
command -v make >/dev/null     || skip "no make"

# build a private copy: the submodule itself stays clean
SRC=$WORK/pjdfstest-c
mkdir -p "$SRC" && ( cd "$TOP/contrib/pjdfstest-c" && tar cf - --exclude=.git . ) | ( cd "$SRC" && tar xf - ) || exit 1
( cd "$SRC" && autoreconf -ifs && ./configure && make ) >"$WORK/build.log" 2>&1 ||
	{ tail -20 "$WORK/build.log"; echo "not ok 1 - build pjdfstest"; exit 1; }

mount_nfs4 92
mkdir "$MNT/work"; cd "$MNT/work" || exit 1
prove -r "$SRC/tests" >"$WORK/prove.log" 2>&1
cd /
tail -3 "$WORK/prove.log"

# failed test files: "tests/<dir>/<nn>.t (Wstat: W Tests: T Failed: F)" with W or F not 0
failed=$(sed -n '/Test Summary Report/,$p' "$WORK/prove.log" |
	awk '/\.t +\(Wstat: /{ w=$3; sub(/\)/,"",w); f=$7; sub(/\)/,"",f); if (w != 0 || f != 0) { n=$1; sub(/.*\/tests\//,"",n); sub(/\.t$/,"",n); print n } }')
tolerated='^symlink/03$'
[ "${NFS_FUSE_TEST_NFSVERS:-4}" = 3 ] && tolerated="$tolerated|^utimensat/09\$"
unexpected=$(echo "$failed" | grep -Ev "$tolerated" | grep -v '^$')

n=0; failed_any=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed_any=1; fi; }
grep -q '^Files=' "$WORK/prove.log";               ok $? "the suite ran to the end"
[ -z "$unexpected" ];                              ok $? "no failing test files${unexpected:+: $(echo $unexpected)}"
mountpoint -q "$MNT";                              ok $? "still mounted at the end"
fusermount3 -u "$MNT" 2>/dev/null
for _ in $(seq 1 50); do pgrep -f "nfs-fuse .*$MNT" >/dev/null || break; sleep 0.2; done
! pgrep -f "nfs-fuse .*$MNT" >/dev/null;           ok $? "the daemon exits after unmount"
echo "1..$n"
exit $failed_any
