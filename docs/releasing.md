# Releasing

How the maintainer cuts a release. There are no firmware files to download:
the project is source only, and a release is a tag with notes.

## Version numbers

[Semantic Versioning](https://semver.org/), tags with a leading `v`, starting at
`v0.1.0`. While the major number is 0, the rules are loose, so we use them this way:

- **minor** (`v0.2.0`): new features, or anything that makes a user do something
  by hand, such as a flash over USB because the update path or the partition
  layout changed. Say so at the top of the notes.
- **patch** (`v0.1.1`): fixes that update over the network without trouble.
- **1.0.0**: when the project stops being called experimental.

## Steps

1. Be on `main`, up to date, with CI green on the commit you want to release.
2. In [CHANGELOG.md](../CHANGELOG.md), rename "Unreleased" to the version and
   date (`## [0.1.0] - 2026-12-18`), add a new empty "Unreleased" above it, and fix
   the links at the bottom (comparison from the previous tag). Commit this as
   `Release 0.1.0`, with sign-off, through a pull request like any other change.
3. Tag that commit with a **signed** tag, using the SSH key that signs commits
   (not the update key), and push it:

   ```bash
   git switch main && git pull
   git tag -s v0.1.0 -m "v0.1.0"      # gpg.format=ssh and user.signingkey set
   git tag -v v0.1.0                   # needs gpg.ssh.allowedSignersFile
   git push origin v0.1.0
   ```

4. On GitHub, create the release from the tag. The notes are the section of
   the changelog for that version, copied. **Attach no files**: no images, no
   SBOM. (The SBOM is a workflow artifact.) Anyone who wants firmware builds it
   from the tagged source.
5. Check the release page and the tag's "Verified" mark.

## The tag and the version on the Tab5

They are separate. The tag is for people reading the repository. The firmware's own version string is a
UTC timestamp (`20261218.101500`): the time of the build, or the one that
`tools/publish.py` signs (see the comment in `CMakeLists.txt`). Nothing in the
build reads the tag, so a build of a tagged checkout shows a timestamp, not
`0.1.0`. `info` on the Tab5 shows it; to find what source a Tab5 runs, you need
the commit it was built from.

## Updating your own Tab5

Publishing an update with `tools/publish.py "what is new"` (see
[docs/updates.md](updates.md)) is not releasing. It signs an image with
your update key for the Tab5s that you run. It needs no tag, no changelog entry
and no GitHub release, and a release needs no publishing.

## Never

- Never put the update key, or any key, in a release, a tag message or the notes.
- Never move or delete a tag after pushing it. Make the next patch version.
