# Security policy

## Supported version

Only the newest version is supported. Fixes go into it and nowhere else. You get
it with `update` on the Tab5, or by flashing over USB (see
[docs/updates.md](docs/updates.md)). Some fixes, such as one in the bootloader,
need a USB flash.

## Report a vulnerability

Please do not open a public issue for a vulnerability.

Use GitHub's private vulnerability reporting: open
`https://github.com/REPOSITORY-URL-NOT-YET-KNOWN/security/advisories/new`
(the repository's Security tab, then "Report a vulnerability"). The link is a
placeholder until the repository is published.

Please say which version you tested (the `info` command shows it), what you did,
and what happened. A way to repeat it helps most.

## What to expect

- A first answer within 14 days.
- Coordinated disclosure: we publish the details after a fix is available, or
  after 90 days at the latest, whichever comes first. If you need a different
  date, tell us.
- Credit in the release notes if you want it. Tell us how you want to be named.

This is a project with one maintainer, so these are the limits we promise, not
a fast service.

## In scope

- The firmware in this repository: console, SSH client, WireGuard, passphrase
  vault, terminal.
- The update path: signature check, installation, the trial of a new version.
- The test and publishing tools (`test/`, `tools/`).

Everything that comes from a server (SSH, the update server) is treated as
untrusted, so a way to crash or fool the Tab5 with hostile server data is in
scope.

## Out of scope

Please report these to their own projects:

- The ESP32-C6's own firmware (ESP-Hosted). Espressif:
  <https://github.com/espressif/esp-hosted-mcu>. This project does not update it.
- ESP-IDF and its components:
  <https://github.com/espressif/esp-idf/security/policy>.
- Third-party code we use: libssh, libsodium, LVGL, libvterm (Neovim's), and the
  WireGuard implementation. Use each project's own policy.

If a flaw in one of them affects the cyberdeck, we still want to hear about it,
so that we can update or work around it.

## How updates are signed

- Whoever builds and flashes a Tab5 makes their own signing key
  (`tools/publish.py --key`). Its public half is compiled into that Tab5's
  firmware; the private half stays on their computer. There is no project-wide
  key, and none is in this repository, in CI or in a GitHub secret.
- An update is a manifest with an Ed25519 signature and the SHA-256 of the
  image. The Tab5 installs nothing that isn't signed with its own key or isn't
  newer than the version it runs. The server only stores files and is not
  trusted.
- A new version runs on trial. If the update server can be reached, the new
  version must log in and check a signed manifest there, or it goes back to the
  version before by itself.
- CI builds without a key, or with a throw-away key made for that run, and
  publishes no image. A build without a key can't install updates.
- If the signing key is lost or leaked, the Tab5 can no longer be updated over
  the network: it has to be flashed over USB with a new key.

## What the passphrase protects

If you set a passphrase (`passphrase set`), the SSH and WireGuard private keys
are stored encrypted (Argon2id, then ChaCha20-Poly1305). Someone who finds the
Tab5 and reads its flash over USB can't use them without guessing the
passphrase.

It does not protect:

- Wi-Fi passwords and saved hosts, which are stored unencrypted.
- A Tab5 that is switched on and unlocked.
- A Tab5 that someone took, changed and gave back: don't type your passphrase
  before you have flashed the software again over USB.

See "If you lose the Tab5" in the [README](README.md).
