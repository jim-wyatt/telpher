# Changelog

All notable changes are listed here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the version numbers
follow [Semantic Versioning](https://semver.org/) ([how releases are made](docs/releasing.md)).

## [Unreleased]

### Added

- Talking to Claude Code instead of typing. `voice NAME` names the saved host that may hear you (off by default; setting
  it takes the passphrase). In a session to that host, hold Ctrl+Space on the Tab5's keyboard and speak: the Tab5
  sends meta+k (ESC k) at an even pace while you hold it, which Claude Code's `/voice` in hold mode can take as
  push-to-talk, and the sound of its microphones on a second channel of the same session, to a command `voice` on that
  host. `MIC` on red in the status bar means the microphone is open; `MIC refused` (the host has no `voice`) or `MIC
  failed` say for 3 seconds why it isn't. It stops when you let go, after 30 seconds, and at the lock, and never
  starts from keys typed over USB. In that session Alt+K typed by hand is held back, so it doesn't start listening.
  What the host needs: [docs/design-voice.md](docs/design-voice.md#on-the-hub-for-the-hub-admin-not-telpher).
- Publishing signs every update a second time, with ML-DSA-65, and puts it on the server as a third file,
  `manifest2`; `manifest` is as before, for versions that know one signature. With an existing key, run
  `tools/publish.py --key-pq` once; publishing now needs OpenSSL 3.5 or later, and a server where the Tab5's
  key may run only one command needs a case for `cyberdeck-update manifest2`
  ([docs/updates.md](docs/updates.md#the-second-signature)).
- When `auto` stops, it says why and when, so a Tab5 found at its console later tells what put it there:
  `Stopped connecting by itself at 02:54 UTC: a key was pressed. auto hub starts it again.` The reasons are a
  key, a session that ended without an error, a refused login, no Wi-Fi it knows, and a Wi-Fi chip that didn't start.

### Changed

- `malloc()` takes PSRAM first for anything over 2 KB (it was 16 KB). With the hub's session, the tunnel and Wi-Fi,
  only about 40 KB of internal RAM was left, and the Wi-Fi chip's driver, which needs it for every packet, already
  ran short at start-up. Now about 80 KB are free.
- The SSH key exchange offers NIST P-384 instead of P-256, for servers that have neither ML-KEM nor Curve25519.
  A server that has only P-256 can't be reached any more.

### Security

- An update needs two signatures now: Ed25519 as before, and ML-DSA-65, which a quantum computer is not known to be
  able to forge. The Tab5 installs nothing if either is missing or wrong. A build with only one of the two public keys
  (`main/update_key.h`, `main/update_key_pq.h`) stops, and names the command that makes the other. The version before
  still checks one signature, so install a second update soon after this one; until then `update back` warns
  ([docs/updates.md](docs/updates.md#the-second-signature)). `info` has a line `updates` that names the signatures.
- `passphrase off` can't leave readable keys next to a passphrase any more. A power cut in the middle used to: the
  Tab5 started locked, with copies of the keys in flash that needed no passphrase. Now one write decides; if the
  power goes after it, the next start finishes the job.
- The same for `passphrase set`: after a power cut at the wrong moment, the readable copies of the keys stayed in
  flash until somebody typed the passphrase. Now the next start deletes them, before the passphrase is asked for.
- `passphrase forget` takes the passphrase away last. A power cut in the middle could leave a Tab5 with no passphrase
  and the saved hosts, `auto`, `voice` or the update host still there, for anybody at the console to change. If one of
  them can't be deleted, the passphrase stays and it says so.
- The microphone closes when you let go of Ctrl+Space, or at the lock, also when the server is slow to answer. Before,
  a server that waited could keep it open, and got the last half second of what it heard once it went on.
- Wrong guesses of the passphrase that can't be counted, because the settings memory is full or failed, each wait
  60 seconds, also after a restart. Before, switching off and on gave the next guess at once.
- While the keys are locked, saying yes to a new server's key counts for that connection only. It used to be saved
  without the passphrase, so someone at the console could make the Tab5 trust a server of their own later.
- A screen dump over USB (Ctrl+T) stops when the Tab5 locks itself in the middle of it. A computer that read it
  slowly could still get the rest of the screen, also what a session printed after the lock.
- `usb keys off` also drops what the cable typed that is still waiting, and stops a screen dump that is under way.
  Before, a computer on the cable could type `usb keys on` right behind it, and the shell ran that next.
- A remembered Wi-Fi network that had a password and now shows as open is not joined without asking. Anyone nearby
  can put up an open network with its name; the Wi-Fi screen joined it when the password failed, and remembered it
  as open.

## [0.3.0] - 2026-12-19

### Added

- An optional WireGuard preshared key (`vpn psk`, `vpn psk off`): mixed into the handshake, it keeps recorded
  tunnel traffic safe even if Curve25519 is broken later. Kept behind the passphrase like the private key; `vpn`
  says whether there is one, never what it is.
- A low-battery notice: at 10% without a charger, `battery low` on red next to the percent in the status bar,
  for a minute, once. It comes again only after the battery was charged above 10%.
- Four libFuzzer targets (`test/fuzz.sh`): the vault, the tunnel's settings, and known and pinned server keys,
  as read back from flash, which whoever holds the Tab5 can change; and the clock chip's time.
- `info` shows the power as a USB power meter does: `7.42 V, 0.52 A in, 3.9 W, 80 %, charging` (`in` while the
  battery charges, `out` while it gives; `full, on USB` when the charger is done).
- `info` shows how much of the settings memory is in use (`settings  412 of 630 entries used`), and says
  when it is nearly full: then nothing new can be saved ([what to do](docs/troubleshooting.md#settings-memory-full)).

### Changed

- The battery percent follows the cells' resting voltage, corrected for the current (a guessed 0.15 ohm inside the
  pack), instead of a straight line from 6.0 to 8.4 V. On a charger it no longer reads high and stalls: once the
  charge current has tapered under 50 mA near the top, it says 100%. The `+` comes on at 30 mA into the battery and
  goes off under 10 mA, so a trickle no longer makes it flicker.
- The lock screen dims the backlight to a tenth of your brightness (5% at the least). A key lights it for
  10 seconds; unlocking brings your brightness back. Your brightness setting is not changed by this.
- `host known` lists every server key the Tab5 has saved, known and pinned: the server's address and
  port, the fingerprint, and `pinned` for a pin. What it reads back from flash is shown without its
  control characters.
- `update back` warns when the Tab5 has a WireGuard preshared key and the version before knows none (versions
  before 20261219.154216, 0.2.0 among them): that version starts the tunnel without it, the hub refuses it, and with
  the update server behind the tunnel it can't fetch an update either. `vpn` and the docs say it too.
- Scrolling inside full-screen programs that read the mouse: there touch and Sym + Aa + up/down turn the
  mouse wheel, so tmux with `set -g mouse on` scrolls back through Claude Code's output, pane by pane.
- The terminal bell sets the "needs you" mark too, when nobody has typed for two seconds. tmux passes
  bells on, so Claude Code in tmux can call with its terminal-bell notifications.

### Fixed

- Docs: using.md, troubleshooting.md, updates.md, how-it-works.md, the README and the web page now say what the
  Tab5 does (messages at the end of a session, which commands ask for the passphrase, the status bar, `auto`,
  updates on trial).
- `keys` now lists Sym + Backspace (Insert).
- Locking no longer counts as a key press: when the Tab5 locked itself, `auto` stopped
  trying to connect again, and a session's "needs you" mark was cleared before the lock screen could show it.
- The Tab5 now locks itself after the pause also when the passphrase was skipped at start: a session
  logged in with a server's password stayed open on the screen for good.
- The screen no longer stands still for seconds while a passphrase is set: the status bar
  waited for the vault, which is busy then, and asked it 60 times a second.
- A clock chip whose year register holds no valid tens digit (after a power loss, or a misread
  on the bus) is no longer taken for a time in the years 2100 to 2159: such a time is not used.
- `vpn set` refuses an endpoint whose port is more than digits: "51820x" or " 51820" was taken
  as 51820, and on the PC a number too big for an int could wrap round to a valid port.
- When the Tab5 locked itself while the start-up "Passphrase:" waited and was unlocked on the lock
  screen, the next line typed (a command, say) went to that prompt as a wrong guess, which also
  made the next one wait. Now the prompt sees that the keys are open and lets it go.
- SSH passwords, keyboard-interactive answers and Wi-Fi passwords are now also written over in the
  keyboard's queue once they have been typed, as the passphrase already was: they stayed in its
  memory until later keys replaced them.
- `forget-host` and `host unpin` now say what they did when another server's key is saved in the
  place of this one's: `forget-host` said it had forgotten a key it had left alone, and `host unpin`
  followed "Not changed" with "wasn't pinned". `forget-host` also says when there was no key to forget.
- Every command that saves something says when it could not, and why, in the same words:
  `Could not save that: the settings memory is full (see troubleshooting).` Before, `vpn set` said
  "That isn't right", the Wi-Fi screen promised to use the network again, `forget-host` said it had
  forgotten, and `update from`, `auto`, `font`, `flip`, `tz`, `usb keys` and `host rm` said nothing.
- A `passphrase off` that fails half way (a key that can't be read, or flash trouble) no longer
  leaves the SSH key readable in flash while the passphrase stays, until the next unlock.

### Security

- A key typed at the moment the Tab5 locks could reach the console or a session behind the lock
  screen: on the other core the lock could wipe the console's queue between the key's choice of
  queue and its arrival there. A key typed at the moment of the unlock could likewise stay behind
  for the lock screen, and become the first letter of the next passphrase.
- `passphrase forget` also deletes the saved hosts, their known and pinned server keys, and `auto`.
  It needs no passphrase, and afterwards nothing asks for one: a stranger could otherwise have
  sent a saved name, and `auto`, to a server of their own without the owner noticing.
- `passphrase forget` also deletes the `claude` host and folder and the update host (`update from`), for
  the same reason. The VPN settings stay, so the tunnel goes on working.
- A pinned or known server key counts only for the host and port it was saved for: another name
  whose short hash is the same no longer uses it, and `host pin`, `host unpin` and `forget-host`
  no longer replace or remove it.
- A password or answer half typed when the login is given up with Ctrl+C is wiped from memory.
- `vpn psk` asks for the preshared key without showing it, like a passphrase. Typed after the command, it was on
  the screen and in its history, in the list that Up brings back (also after `lock`), in the console's memory, and in
  the screen dump over USB (Ctrl+T). `vpn psk KEY` is now refused: the screen is cleared, the line is dropped from
  that list and wiped.
- The WireGuard keys are wiped from `vpn.c`'s memory before they are read again and when the tunnel can't start: a
  removed preshared key stayed in RAM when the private key couldn't be read (after `passphrase forget`), and the
  private key stayed while the preshared key was damaged.
- When the settings memory is full, the clock chip no longer takes a network time whose move can't be
  saved: the next start would have begun from it with nothing counted, so a hostile Wi-Fi could have moved
  the clock a day further at every start.
- Switching Wi-Fi networks no longer fails when the old network's goodbye comes late: it made the Tab5 try the
  old network again, and the Wi-Fi chip then refused the new one as "already connecting".
- A Wi-Fi network saved while the settings memory was full, or while the power went, could be remembered with
  another network's password, or with none. Now such a network is not remembered at all, and the others are kept.
- A slow network, or someone on it who held back each answer, could make the check of a new version on trial
  take over three minutes and send the version back. Now only a check in which nothing moved for a minute counts as hanging.
- An SSH session no longer ends as "Connection lost." when a key is typed, or the terminal answers a
  question in the text, just as a long output ends: the rest of the output is shown and the session ends normally.
- An SSH session shows the server's error output (stderr) when the server sends it apart from the rest. Unread,
  it kept the session open after the server had ended it.
- The SSH client offers a fixed list of ciphers (ChaCha20-Poly1305, AES-GCM, AES-CTR) and MACs (HMAC with
  SHA-2) instead of libssh's defaults, so a newer libssh can't widen it; aes192-ctr is no longer offered.
  If libssh refuses one of the lists, the login stops instead of going on with its defaults.
- `host` shows saved hosts and pins without their control characters: escape codes put into the
  flash no longer reach the screen.

## [0.2.0] - 2026-12-19

### Added

- A "needs you" mark: an orange ✻ in the status bar and on the lock screen, and the keyboard's right light,
  when a program in the session asks for attention with OSC 9 or OSC 777 (Claude Code can, from a hook).
- Touch scrolling: drag a finger over the text to scroll the history, tap to go back to the live screen.
- The screen dump over USB (Ctrl+T) ends with the status bar as text.
- A threat model and assurance case ([docs/threat-model.md](docs/threat-model.md)):
  what the Tab5 protects, who could attack it and from where, the trust boundaries,
  what in the code stops each threat, and the known gaps.

### Changed

- The firmware is built with stack canaries (`-fstack-protector-strong`): an overflowing buffer on the stack is caught before the function returns.
- Builds are reproducible: the same commit gives the same images, byte for byte, so
  anyone can build a release again and compare it ([how](docs/releasing.md#building-a-release-again)).
  The version is now the time of the last commit, not of the build, and the app no
  longer carries its build date.
- A pre-commit hook runs clang-format 18 on the changed lines of C files, as CI's
  `format` job does, so a pull request no longer fails there first.
- `host add` refuses what `ssh` would refuse later (a bad port, odd characters in the host, a name
  with an @ in it), instead of saving it.

### Fixed

- `auto` waited 32 s once between tries, after 16 s, before it settled at its longest wait of 30 s.
- A lock screen text with more lines than the screen has rows would have been drawn starting above
  the first row, into memory in front of the screen's cells. The lock screen's own texts have five
  lines at most, so this could not happen yet; now the first lines are shown, from the top.
- The log of each task's unused stack wrote past the end of its line, and lost the tasks, when the
  text that says when it was taken was longer than about 130 characters. No caller passes one that
  long yet; it is now cut to 40.
- After a server reset the connection during the login, the socket could be closed twice, and the
  second time it could hit a connection another part of the app had just opened.
- A key that is in flash but can't be read (flash trouble) counted as missing, so a new SSH or
  WireGuard key could be made in its place, which the servers and the hub don't know. Now it counts
  as damaged, and nothing is replaced.
- `ping`: when esp_ping fell silent for ten seconds in the middle, `ping` freed the queue its task
  still used for the answers that came later. It now leaves that queue.
- `usb keys off`: an Esc typed over USB just before typing over USB was switched off could still
  reach the console afterwards.
- The Wi-Fi screen wiped a password from memory once it was used, but not one cancelled with Ctrl+C
  halfway through typing it.
- `vpn set` with an address, `host:port` or network longer than the tunnel reads back (leading zeros, a
  port with many digits) said yes and saved it, but the tunnel then never started, as if nothing was set.
  These are now refused.
- A new version on trial whose check of the update path hung for three minutes, and which then could
  not restart into the version before, was kept after all if the check came back with the manifest
  later. Now it stays given up, and the next restart goes back, as the trial intends.
- `host pin`, `host unpin` and `forget-host` with the longest `user@host:port` cut off the end of the port
  (`:2222` became port 2) and acted on the wrong port.
- `claude user@host FOLDER` with a folder of 100 characters or more saved it, but then started in `~`
  without a word; a `user@host` too long to be read back showed the help as if nothing was set. Both
  are now refused as too long.
- `passphrase off`, while the keys were locked: Ctrl+C at the question for the passphrase asked for it
  once more.
- `date` and the clock's news with a time zone whose name doesn't fit in the line printed undefined
  bytes; now the date is shown without the zone. A network time too far off for a date is shown in
  seconds.

### Security

- Wi-Fi names from the air must be proper UTF-8 without control codes, now also without C1 codes
  (U+0080 to U+009F, or the same as raw bytes), halves of UTF-16 pairs or numbers past U+10FFFF.
  The screen dump over USB carries the name of the network, and some terminals on the computer act
  on C1 codes as they do on ESC [. A new fuzz target checks the rule against Unicode's table of
  well-formed bytes; another fuzzes what is typed over USB.
- A server's saved key is now kept with the server's name, and only counts for that
  name. Before, it was filed under a short hash of the name alone, so a name made to
  share that hash could stand in for another server. Keys saved by older versions
  still count, and get their name the next time they are used.

## [0.1.0] - 2026-12-19

The first release.

### Added

- A console on the M5Stack Tab5 with its keyboard: commands, history, and a status bar
  with the name of the host, the Wi-Fi signal, the time zone, and whether the
  settings are locked or a new version is on trial.
- A terminal with true colour, 1000 lines of history, three text sizes and the
  "dim" attribute, built on libvterm with changes that make hostile output
  harmless (tested with a fuzzer).
- An SSH client: login with a key, a password or keyboard-interactive; server key
  checking, pinning of a server's key, saved hosts, and reconnection to one
  saved host. Claude Code can be started on a remote computer with `claude`.
- Wi-Fi settings that remember 8 networks, and a clock (RX8130 real-time clock, network
  time taken only within limits, time zones).
- WireGuard, so a computer at home is reachable from any network.
- A passphrase at startup that encrypts the SSH and WireGuard keys.
- Updates over the network, signed with a key of the owner's own, with a trial
  period: a version that can't fetch updates again is undone by itself.
- Drivers for the Tab5's power monitor (INA226) and clock chip (RX8130).
- Tests that run on a PC: terminal, keymap, renderer, fuzzing, update signatures,
  the passphrase, and the SSH client against a real `sshd`; `test/deck.py` to
  drive a real Tab5 over USB.
- Coverage-guided fuzzing with libFuzzer (`test/fuzz.sh`) of the terminal, the update
  manifest, the network time rules, the status bar and the host argument; in CI on
  every push and pull request, and longer once a week.
- A project site with a demo player, and guides for someone new to embedded devices.
- Checks and automation: pre-commit hooks, CI (unit tests, firmware build, PC tests,
  site), CodeQL, OpenSSF Scorecard, a supply-chain workflow, Dependabot, an SBOM,
  licence data in REUSE form, and a security policy.
- Pull request checks in CI: a sign-off (DCO) check of every commit, and a
  clang-format check of the changed lines (neither is required to merge).
- Contribution files: contributing guide, code of conduct, issue and pull request
  templates, third-party notices and release rules.
- docs/debugging.md: the log, crashes, the screen as text, and a debugger on the Tab5.
- Releases built by CI from the signed tag, with a signed build attestation. The
  firmware is attached for a first install over USB; it has no update key, so it
  can't install updates over the network.
- A coverage report of the PC tests (`tools/coverage.sh`, and in CI), and a second
  CodeQL scan of the C code built on a PC.

### Changed

- IPv6 is left out of the firmware (36 KB): nothing gave the Tab5 an IPv6 address.
- The project is called Telpher; it was first called cyberdeck. Settings, the
  update header and the update server's folder keep the first name, so nothing
  already set up has to change. The firmware file is now `build/telpher.bin`.
- The SSH client closes its socket after every session, applies a time limit to the
  login, and no longer closes the login socket twice.
- `help` describes `date`, `clear`, `restart` and `help`; a network time that was
  refused is described plainly ("3 days later than this Tab5's clock"), also for
  very large differences.
- Examples in the documentation use names and documentation addresses only.
- The ESP-IDF container in CI is pinned by digest, and workflows run with the
  least permissions they need.

### Fixed

- A terminal integer overflow on a very long OSC number, found by the new libFuzzer targets.
- `claude user@host` asks for the passphrase, like `auto` and `host add`, before it
  changes which computer the Tab5 connects to.
- A CR LF typed over USB counts as one Enter; the Wi-Fi screen and the status bar
  show the same signal bars; `info` reads the real CPU speed; libsodium is set up
  at start rather than by the VPN; the real-time clock's time is checked digit by digit.
- A terminal over-read after ESC, and an unsafe shift in the DECRQSS request.
- A message when the settings were lost; the unused stack of every task is logged.
- Decoding of UTF-8 from outside in the status bar.

[Unreleased]: https://github.com/jim-wyatt/telpher/compare/v0.3.0...HEAD
[0.3.0]: https://github.com/jim-wyatt/telpher/compare/v0.2.0...v0.3.0
[0.2.0]: https://github.com/jim-wyatt/telpher/compare/v0.1.0...v0.2.0
[0.1.0]: https://github.com/jim-wyatt/telpher/releases/tag/v0.1.0
