# Contributing to nfs-fuse

Bug reports and patches are welcome: https://github.com/openunix/nfs-fuse

## Patches

- Work on a branch and open a pull request against `main`; `main` is not
  pushed to directly.
- Build and run the tests: `./autogen.sh && ./configure && make && make check`.
  The NFS tests (t0012 and later) need root, `/dev/fuse` and a running kernel
  NFS server; they are skipped without them. The pjdfstest runs (t0016,
  t0017), the xfstests run (t0023) and the NFSv3 ACL test (t0026) also need
  their submodules (`git submodule update --init contrib/...`, see
  `contrib/README.md`) and are skipped otherwise.
- To build with the libnfs of the submodule `contrib/libnfs` instead of the
  system's: `./configure --with-internal-libnfs` (needs cmake).
- A change that fixes a bug should come with a test that fails without it.
- Keep a commit to one change and explain why in the message.
- New source files start with a licence header and, as the tree gets
  SPDX tags, an `SPDX-License-Identifier`; see `docs/licensing.md`.

## Sign-off

By adding `Signed-off-by: Your Name <you@example.org>` to a commit
(`git commit -s`) you certify the Developer Certificate of Origin,
https://developercertificate.org/ : that you wrote the change or have the
right to submit it under the licence of the file it changes.

## Code style

C in the style of the existing code (kernel style: tabs of 8, braces on the
same line for control flow). Every FUSE request gets exactly one reply, and
every reply that carries an inode adds one to the inode's lookup count; see
`docs/design.md`.

Every file needs a licence and a copyright: an `SPDX-License-Identifier` line in the file, or an entry in `REUSE.toml` for files that cannot carry one. CI runs `reuse lint` (`pip install reuse`, then `reuse lint` in the top directory).

## Releases

1. On a branch run `.github/scripts/bump-version.sh X.Y.Z`. It sets the version
   in `configure.ac` and the two man pages and dates the `Unreleased` section of
   `NEWS`. Check that `NEWS` says what changed, open a pull request, and merge
   it when CI is green.
2. In GitHub, Actions, Release, "Run workflow" with version `X.Y.Z`. It checks
   that the sources have that version, that the commit is on `main` and that its
   CI is green, runs `make distcheck`, tags the commit `vX.Y.Z` and publishes
   the release with `nfs-fuse-X.Y.Z.tar.gz`, its `.sha256`, and the `NEWS`
   section as the notes. "dry run" stops after the checks and the build.

For a signed tag, push it yourself instead of step 2
(`git tag -s vX.Y.Z -m "nfs-fuse X.Y.Z" && git push origin vX.Y.Z`); the same
workflow builds and publishes the release.
