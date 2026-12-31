#!/bin/bash
# Command line handling of nfs-fuse: version, help, and the error messages for
# missing or bad arguments.  Nothing is mounted and no server is needed.
# Run from the tests build directory (as "make check" does): the binary is
# ../fuse/nfs-fuse.

nfs=nfs-fuse
path=../fuse/
[ -x "$path$nfs" ] || { echo "SKIP: $path$nfs is not built"; exit 77; }

n=0; failed=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok $n - $2"; else echo "not ok $n - $2"; failed=1; fi; }

# match_out REGEX [2>&1] CMD...: the whole output must match REGEX from its first character
# ("^" in the pattern anchors at the start of the output, as in the Perl version)
match() {
	local re=$1 merge=$2 out; shift 2
	if [ "$merge" = 1 ]; then out=$("$@" 2>&1); else out=$("$@" 2>/dev/null); fi
	[[ $out =~ $re ]]
}

cmd="$nfs -V";       match '[0-9]\.[0-9]\.[0-9]' 0 $path$cmd;   ok $? "$cmd"
cmd="$nfs -V (licence notice)"; match 'GNU GPL version 3 or later' 0 $path$nfs -V; ok $? "$cmd"
cmd="$nfs --version"; match '[0-9]\.[0-9]\.[0-9]' 0 $path$cmd;  ok $? "$cmd"
cmd="$nfs -h";       match "^usage: $nfs" 0 $path$cmd;          ok $? "$cmd"
cmd="$nfs --help";   match "^usage: $nfs" 0 $path$cmd;          ok $? "$cmd"

# This is a libfuse limitation, not going to fix it.
cmd="$nfs -h xx yy"; ! match "^usage: $nfs" 1 $path$cmd;        ok $? "$cmd"

cmd="$nfs";          match "^$nfs: no nfs target" 1 $path$cmd;  ok $? "$cmd"
cmd="$nfs xx";       match "^$nfs: no mount point" 1 $path$cmd; ok $? "$cmd"
cmd="$nfs xx yy";    match "^fuse: bad mount point" 1 $path$cmd; ok $? "$cmd"

mnt=temp_mount
mkdir "$mnt" 2>/dev/null
[ -d "$mnt" ]; ok $? "$mnt exists"

cmd="$nfs xx $mnt"
match "^$nfs: remote share not in" 1 $path$nfs xx "$mnt";                   ok $? "$cmd"
for opt in nfsvers=1 nfsvers=5 vers=2 vers=6; do
	cmd="$nfs -o $opt xx:yy $mnt"
	match "^$nfs: unsupported NFS version" 1 $path$nfs -o "$opt" xx:yy "$mnt"; ok $? "$cmd"
done

rmdir "$mnt" 2>/dev/null
[ ! -d "$mnt" ]; ok $? "$mnt removed"

echo "1..$n"
exit $failed
