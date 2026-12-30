# Security policy

## Supported version

Only the newest version is supported. Fixes go into it and nowhere else. You get
it with `update` on the Tab5, or by flashing over USB (see
[docs/updates.md](docs/updates.md)). Some fixes, such as one in the bootloader,
need a USB flash.

## Report a vulnerability

Please do not open a public issue for a vulnerability.

Use GitHub's private vulnerability reporting: open
`https://github.com/jim-wyatt/telpher/security/advisories/new`
(the repository's Security tab, then "Report a vulnerability").

Please say which version you tested (the `info` command shows it), what you did,
and what happened. A way to repeat it helps most.

## What to expect

- A first answer within 14 days.
- Coordinated disclosure: we publish the details after a fix is available, or
  after 90 days at the latest, whichever comes first. If you need a different
  date, tell us.
- Credit: the reporter is named in the security advisory and in the changelog
  entry of the fix, unless you ask not to be. Tell us how you want to be named,
  or that you want to stay anonymous.

This is a project with one maintainer, so these are the limits we promise, not
a fast service.

## In scope

- The firmware in this repository: console, SSH client, WireGuard, passphrase
  vault, terminal, push-to-talk (a way to open the microphone without Ctrl+Space
  held on the Tab5's keyboard, or towards another host than `voice`'s, is in
  scope).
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

If a flaw in one of them affects Telpher, we still want to hear about it,
so that we can update or work around it.

## How updates are signed

- Whoever builds and flashes a Tab5 makes their own signing key
  (`tools/publish.py --key`). Its public half is compiled into that Tab5's
  firmware; the private half stays on their computer, encrypted with a
  passphrase that `tools/publish.py` asks for only after the build has finished
  (so nothing the build runs can see it). It signs only a clean git tree and
  prints the commit it signed. A key made by an older version of the script is
  not encrypted; the script prints the `openssl` command that encrypts it.
  There is no project-wide key, and none is in this repository, in CI or in a
  GitHub secret.
- An update is a manifest with the SHA-256 of the image and two signatures,
  Ed25519 and ML-DSA-65 (which a quantum computer is not known to forge). The
  Tab5 installs nothing that doesn't carry both, from its owner's keys, or isn't
  newer than the version it runs. The server only stores files and is not
  trusted. Versions from before the second signature (0.2.0 among them) check
  Ed25519 only.
- A new version runs on trial. If the update server can be reached, the new
  version must log in and check a signed manifest there. It goes back to the
  version before by itself only when the update server, after it has shown its
  known key, refuses the Tab5's signature or sends something other than the
  signed manifest. Failures before that (a key exchange that fails, a
  connection that breaks off) don't count, so that others on the network can't
  send a new version back. The update server itself can: whoever controls it
  can keep a Tab5 on the version before, but not make it install anything.
- CI builds without keys, or with throw-away keys made for that run, and
  publishes no image. A build without keys can't install updates.
- If a signing key is lost or leaked, the Tab5 can no longer be updated over
  the network: it has to be flashed over USB with a new key.

## What the passphrase protects

If you set a passphrase (`passphrase set`), the SSH and WireGuard private keys
are stored encrypted (Argon2id with 16 MB and three passes, about 3 seconds on
the Tab5, then ChaCha20-Poly1305). Someone who finds the Tab5 and reads its
flash over USB can't use them without guessing the passphrase. Passphrases of
less than 12 characters are accepted with a warning.

Guessing on the Tab5 itself is slowed down: after each wrong passphrase the
next guess waits 2, 4, 8 ... up to 60 seconds. The count is kept in flash and
the wait applies again after a restart, so pulling the plug gains nothing. If the
count can't be saved (the settings memory is full), the first guess after every
start and the next one after a wrong guess wait the full 60 seconds. It covers
every way of typing (the keyboard and the USB cable).

**Locking again.** `lock`, or 15 minutes without a key press (`lock after`),
removes the unlocked data key from RAM, hides the console behind a lock screen
and sends every key to it until the passphrase is typed. Also:

- An SSH session that was open **keeps running** underneath, so a Claude Code
  session survives. No key reaches it and its picture is not drawn, but the
  session itself is not ended: a program that prints something or a server that
  asks for something goes on without you. Its key was used at login and isn't
  needed again. If it drops while locked it can't log in again with the key until
  you unlock.
- The **microphone closes**, if you were talking, and can't open again until
  you unlock.
- The **WireGuard tunnel keeps running, and its private key stays in RAM**
  (the tunnel needs it for every new handshake). `lock` does not stop the tunnel,
  and somebody who could read the Tab5's RAM could still find the key.
- The terminal's earlier text is not erased, only not drawn; the screen dump
  over USB is silent while locked.
- Memory used for checking a passphrase (Argon2's work area) is wiped after each
  guess, and the passphrase's text is overwritten in the console's buffers and
  in the key queues. What the USB driver's own buffer held is not under our control.
- Nothing is protected against somebody who holds the Tab5 *while it is
  unlocked*.

**What needs the passphrase.** What decides whom the Tab5 trusts or where code
comes from: `host add`, `host rm`, `host pin`, `host unpin`, `forget-host`,
`auto`, `voice`, `update from`, `update back`, `lock after`. Without that, somebody who
Ctrl+C'd past the start-up question could point the Tab5 at their own server.
A new server's key can still be accepted then, but only for that connection: it
is not saved.
`passphrase forget` stays open: it deletes the keys, which is what forgetting
the passphrase means.

**A damaged lock is still a lock.** If the saved lock can't be read, the Tab5
behaves as locked for good (no key is stored unprotected, nothing is opened)
and says so; `passphrase forget` starts over.

**USB input.** A computer on the USB cable can type on the Tab5 and read its
screen as text (Ctrl+T). That is how `test/deck.py` works, and it is on by
default. `usb keys off` stops both; switching it on again needs the Tab5's own
keyboard and the passphrase. This does not keep out somebody who holds the
Tab5: the USB port can still be used to flash a new program (this firmware does
not switch that off; see "If you lose the Tab5" in the [README](README.md)),
which is why a Tab5 that someone else had must be flashed again before you type
your passphrase into it.

It does not protect:

- Wi-Fi passwords and saved hosts, which are stored unencrypted.
- A Tab5 that is switched on and unlocked.
- A Tab5 that someone took, changed and gave back: don't type your passphrase
  before you have flashed the software again over USB.
- The WireGuard key while the tunnel runs, see above.

See "If you lose the Tab5" in the [README](README.md).
