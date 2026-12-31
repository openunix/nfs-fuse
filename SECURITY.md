# Security policy

nfs-fuse runs as the user who mounts the file system, sends NFS requests with
that process's credentials (AUTH_SYS) and, with `allow_other`, serves other
local users. See the SECURITY section of nfs-fuse(5).

## Reporting a vulnerability

Please do not open a public issue. Use GitHub's private reporting:
https://github.com/openunix/nfs-fuse/security/advisories/new

You should get an answer within a week. Fixes go into `main` and the next
release; the advisory is published after the fix.

## Supported versions

Only the current `main` and the latest release.
