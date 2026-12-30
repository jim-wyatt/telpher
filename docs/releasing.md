# Releasing

How the maintainer cuts a release. A release is a signed tag; the rest is done
by [release.yml](../.github/workflows/release.yml): it builds the firmware from
the tagged source, records a signed build attestation for it, and publishes the
release with the changelog section as notes and the firmware attached.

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

4. Pushing the tag starts the Release workflow. It attaches:
   - `telpher-vX.Y.Z.zip`: the four images and `flash_args`, for a first install
     over USB (unzip, then `esptool --chip esp32p4 -p PORT -b 921600 write-flash @flash_args`);
   - `telpher-vX.Y.Z.bin`: the application image alone;
   - `telpher-vX.Y.Z.intoto.jsonl`: the build attestation, also stored on GitHub;
   - `SHA256SUMS`.

   These images are built **without an update key**: they can't install updates
   over the network (see [updates.md](updates.md)). The SBOM stays a workflow artifact.
5. Check the release page, the tag's "Verified" mark, and the attestation:
   `gh attestation verify telpher-vX.Y.Z.zip --repo jim-wyatt/telpher`.

## Checking a release (for users)

Nothing here needs a key from the maintainer:

- **The files.** Check the download against `SHA256SUMS` (`sha256sum -c SHA256SUMS`).
- **Where they were built.** `gh attestation verify telpher-vX.Y.Z.zip --repo jim-wyatt/telpher`
  checks the signed build attestation (Sigstore, issued to the release workflow of
  this repository). It proves which commit and workflow built the file.
- **The tag.** Tags are signed with the maintainer's SSH signing key. GitHub shows
  "Verified" on the tag, and the public key is published at
  `https://api.github.com/users/jim-wyatt/ssh_signing_keys`. To check on your
  computer: put that key in an allowed-signers file (`jim-wyatt <key>`), set
  `gpg.ssh.allowedSignersFile` to it, and run `git tag -v vX.Y.Z`.

The signing key of the tags lives only on the maintainer's computer, not on GitHub
or in CI. The images here carry no update key; see [updates.md](updates.md) for
the signatures of updates.

## The tag and the version on the Tab5

They are separate. The tag is for people reading the repository. The firmware's own version string is a
UTC timestamp (`20261218.101500`): the time of the last commit, or the one that
`tools/publish.py` signs (see the comment in `CMakeLists.txt`). Nothing in the
build reads the tag, so a build of a tagged checkout shows a timestamp, not
`0.1.0`. `info` on the Tab5 shows it; for a release, it is the time of the
tagged commit (`git log -1 --format=%cd vX.Y.Z`).

## Building a release again

The same commit always gives the same images, byte for byte: the build takes its
time from the commit, leaves out its own date and the folders it ran in
(`sdkconfig.defaults`), and the components are pinned in `dependencies.lock`.
So anyone can check that a release's image was built from the tagged source,
with the same ESP-IDF container that release.yml uses (Docker or Podman):

```bash
git clone https://github.com/jim-wyatt/telpher && cd telpher
git checkout vX.Y.Z
docker run --rm -v "$PWD:/project" -w /project \
  espressif/idf:v6.1.1@sha256:2b4f966c37eaedc19542b0637a5f850b2eff9478d8e858192aa0073d92c2dc91 \
  bash -c 'git config --global --add safe.directory /project && idf.py build'
sha256sum build/telpher.bin       # the same as telpher-vX.Y.Z.bin in SHA256SUMS
```

The checkout must be clean and have no `main/update_key.h` or `main/update_key_pq.h`, like the release
build. The zip's own checksum differs (a zip records when its files were
written), but the images in it are the same as `build/bootloader/bootloader.bin`,
`build/partition_table/partition-table.bin`, `build/ota_data_initial.bin` and
`build/telpher.bin`. The `same image twice` job of
[supply-chain.yml](../.github/workflows/supply-chain.yml) checks this every week
and whenever the firmware's sources change: it builds twice in two folders and
compares the bytes.

## Updating your own Tab5

Publishing an update with `tools/publish.py "what is new"` (see
[docs/updates.md](updates.md)) is not releasing. It signs an image with
your update key for the Tab5s that you run. It needs no tag, no changelog entry
and no GitHub release, and a release needs no publishing.

## Never

- Never put the update key, or any key, in a release, a tag message or the notes.
- Never move or delete a tag after pushing it. Make the next patch version.
