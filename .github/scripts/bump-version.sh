#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Prepare a release: ./.github/scripts/bump-version.sh 0.3.8
#
# Sets the version in configure.ac and in the two man pages (with the month),
# and turns the "Unreleased" heading of NEWS into "<version> (<date>)".
# Commit the result on a branch, merge it, then run the "Release" workflow.
set -eu

ver=${1:?usage: $0 VERSION (for example 0.3.8)}
case $ver in
[0-9]*.[0-9]*.[0-9]*) ;;
*) echo "$0: '$ver' is not X.Y.Z" >&2; exit 1 ;;
esac

cd "$(dirname "$0")/../.."
export LC_ALL=C
day=$(date +%Y-%m-%d)
month=$(date '+%B %Y')

grep -q '^Unreleased$' NEWS || { echo "$0: NEWS has no Unreleased section" >&2; exit 1; }
grep -q "^$ver " NEWS && { echo "$0: NEWS already has $ver" >&2; exit 1; }

sed -i "s/^AC_INIT(\[nfs-fuse\], \[[^]]*\]/AC_INIT([nfs-fuse], [$ver]/" configure.ac
for m in man/mount.nfs-fuse.8 man/nfs-fuse.5; do
	sed -i "1s/\"[A-Za-z]* [0-9]*\" \"nfs-fuse [^\"]*\"/\"$month\" \"nfs-fuse $ver\"/" "$m"
done
sed -i "s/^Unreleased\$/$ver ($day)/" NEWS

git --no-pager diff --stat
