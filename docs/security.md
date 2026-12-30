# What to expect from Telpher's security

This page says what the software is meant to protect, and what it is not. The
details are in [SECURITY.md](../SECURITY.md) (reporting, updates, the passphrase),
[how-it-works.md](how-it-works.md) (why the code is the way it is) and
[threat-model.md](threat-model.md) (who could attack, from where, what stops them,
and what remains).

Telpher is **experimental** and has been tested on one Tab5. Read this as the
goals the code is written to, not as a guarantee.

## What you can expect

**Hostile servers can't take over the Tab5.**
Everything a server sends is untrusted. Terminal output goes through libvterm,
whose changes for this project (marked `HARDENED`) stop it from writing out of
bounds, hanging or stopping on bad input; text from error messages and server
questions goes through `harmless()`, which replaces control characters. The
terminal code, the update manifest and the network time are fuzzed
(`test/fuzz.sh`, `test/run.sh fuzz`), and so is what is read back from flash:
the vault, the tunnel's settings and the known and pinned server keys. A server that asks the client to open
channels (forwarded ports, X11, an agent) is refused. If you find a way to crash
or fool the Tab5 with server data, that is a vulnerability: report it.

**You talk to the server you meant to.**
The SSH client saves a server's key on first use, after you said yes, and
refuses to connect if it changes (`forget-host` accepts a new one).
`host pin` ties a server to one key you give in advance, so there is not even a
first-use question. The key exchange uses elliptic curves only, with a
post-quantum part (ML-KEM) first; no RSA with SHA-1, no certificates. Ciphers
and MACs are a fixed list: no CBC, no SHA-1.

**Your keys are encrypted, if you set a passphrase.**
With `passphrase set`, the SSH and WireGuard private keys are stored encrypted
(Argon2id, then ChaCha20-Poly1305). Guessing on the Tab5 is slowed down after
each wrong try, and the wait survives a restart. The Tab5 locks itself after 15
minutes without a key press, or at once with `lock`. Settings that decide whom
the Tab5 trusts or where code comes from (`host add`, `update from` and others)
need the passphrase too.

**Updates are signed and can be undone.**
The Tab5 installs an update only if it is signed with both keys whose public
halves were built into it (Ed25519, and ML-DSA-65 against future quantum
computers), and is newer than the running version. The update server
only stores files and is not trusted. A new version runs on trial: if it can't
fetch a signed manifest again, the Tab5 goes back to the version before. There
are no project-wide update keys; each person who builds makes their own.
Releases on GitHub carry a signed build attestation ([releasing.md](releasing.md)).

**The clock can't be pushed far.**
Network time (which is not authenticated) is accepted only within limits set in
`main/clock_rule.c`; more needs your yes in `date`. This protects the WireGuard hub,
which would otherwise refuse the Tab5's handshakes.

## What you can't expect

- **A Tab5 in someone's hands while it is on and unlocked.** They can do what you can.
- **Encrypted flash.** The ESP32's flash encryption is not used (it can't be undone
  and makes USB installs hard). Wi-Fi passwords and saved hosts are stored
  unencrypted, and so are the keys if you set no passphrase. Anyone with the Tab5
  and a USB cable can read them, and can flash other software onto it.
- **A Tab5 that someone had and gave back.** It may run changed software that
  listens. Flash it again over USB before you type your passphrase.
- **WireGuard's key while the tunnel runs.** It stays in RAM after `lock`; the
  tunnel goes on running too.
- **An SSH session that was open when it locked.** It goes on running underneath.
- **The security of your servers.** Telpher protects the Tab5's side. A weak
  password or an out-of-date server is still a risk, as is the WireGuard hub.
- **Protection from the Wi-Fi chip's firmware** (ESP32-C6, ESP-Hosted), which this
  project doesn't update, or from flaws in ESP-IDF and the libraries it uses
  (libssh, libsodium, libvterm and the WireGuard code). We update them and watch
  for known flaws (SBOM check, CodeQL, Dependabot), but they are not ours.
- **Secrecy of what the Tab5 shows or of network time requests.** Time requests (NTP)
  and pings are in clear text.
- **Safety from a computer or charger you plug the Tab5 into.** The USB port also
  carries a debug interface and can install other software, whatever `usb keys`
  says. Use your own computer, or a charge-only cable
  ([threat-model.md](threat-model.md), 5.5).

If you lose the Tab5, see "If you lose the Tab5" in the [README](../README.md).
