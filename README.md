# Telpher

[![Status: experimental](https://img.shields.io/badge/status-experimental-orange)](#status)
[![Licence: MIT](https://img.shields.io/badge/licence-MIT-blue)](LICENSE)
[![ESP-IDF v6.1.1](https://img.shields.io/badge/ESP--IDF-v6.1.1-red)](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/)
[![Board: M5Stack Tab5 (ESP32-P4)](https://img.shields.io/badge/board-M5Stack%20Tab5%20(ESP32--P4)-lightgrey)](https://docs.m5stack.com/en/core/Tab5)
[![OpenSSF Scorecard](https://api.scorecard.dev/projects/github.com/jim-wyatt/telpher/badge)](https://scorecard.dev/viewer/?uri=github.com/jim-wyatt/telpher)
[![OpenSSF Best Practices](https://www.bestpractices.dev/projects/18375/badge)](https://www.bestpractices.dev/projects/18375)

A pocket terminal: firmware that turns the [M5Stack Tab5](https://docs.m5stack.com/en/core/Tab5)
tablet and its [keyboard](https://docs.m5stack.com/en/tab5/Tab5_Keyboard) into a console and
SSH client. Its terminal is good enough for vim, tmux, htop and Claude Code, running on a computer you
reach over Wi-Fi, if you like through a built-in WireGuard tunnel.

A telpher is a small car that runs along an overhead wire to a place you can't
reach on foot: one small machine on a line to a computer somewhere else.

![vim with coloured source code, drawn on a PC with the Tab5's own drawing code](docs/screen.png)

- **SSH** with a key or a password, server key checking (pinned to one key if you
  like), and automatic reconnection to one saved host.
- **Terminal** with true colour, 1000 lines of history and three text sizes
  (up to 128 × 35 characters).
- **Wi-Fi settings screen**; remembers 8 networks.
- **WireGuard**, so that a computer at home is reachable from any network.
- **Passphrase at startup**, if you want one: it encrypts the SSH and WireGuard
  keys, so that a lost Tab5 doesn't give them away. With one, the Tab5 also
  locks itself after 15 minutes without a key press.
- **Updates over the network**, signed with a key of your own. A version that
  doesn't work is undone by itself.

## Why

A small tablet with a real keyboard makes a good screen for a computer that lives somewhere
else: a desk at home, a server, a cloud machine. The Tab5 hardware is up to it, but it comes with
demo software, not a terminal. This firmware makes it one, and nothing else: no apps, no
accounts, and every part of it is a C file you can read ([how it works](docs/how-it-works.md)).

## Status

**Experimental.** It has been tested on one Tab5 only, and there are no stable releases yet:
you build it from source, and things may still change. It is not a finished product.
Each release on GitHub carries a ready-made image for a first install over USB, with a
build attestation that shows it was built from the tagged source. That image has no
update key, so it can't install updates over the network: to update over the network,
you build your own (the guide takes you through it).

It was tested on the Tab5 with the ST7121 display (look at the sticker on the back), an
ESP32-P4 chip revision 1.3, and the Wi-Fi chip's factory firmware (1.4.1). Other
versions may work; please say so in an issue, whether it did or not. Networks: IPv4 only.

## What you need

- An **M5Stack Tab5** and the **Tab5 Keyboard**, M5Stack's keyboard accessory for it. There is **no on-screen
  keyboard**; without the Tab5 Keyboard you can only type from a computer over USB.
- A **USB-C cable that carries data**, not one that only charges. The Tab5's
  USB-C port is used for installing the software and for charging.
- A **computer** to build and install from. Linux is what this was developed on; macOS and
  Windows should work, because Espressif's tools do, but are not tested here.
  It needs [ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/get-started/)
  **v6.1.1** (Espressif's development kit for its chips) and a command line you
  are comfortable with. You can work in VS Code or from a terminal.
- To be useful afterwards: a computer with an **SSH server** to log in to. Optional:
  a **WireGuard server** (the "hub") to reach that computer from other networks.

## Install

The full guide, step by step and for each system, is in
[docs/getting-started.md](docs/getting-started.md). In short:

1. Install ESP-IDF **v6.1.1**: [Linux](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/get-started/linux-setup.html),
   [macOS](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/get-started/macos-setup.html),
   [Windows](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/get-started/windows-setup.html),
   or the [VS Code extension](https://docs.espressif.com/projects/vscode-esp-idf-extension/en/latest/installation.html).
   In every new terminal, activate it first; afterwards `idf.py --version` prints `ESP-IDF v6.1.1`.
2. Get this repository and open its folder in your terminal.
3. Optional but recommended, once: make the key that signs updates (without it, the Tab5 can't
   install updates over the network):
   `tools/publish.py --key`
4. Connect the Tab5's USB-C port to the computer and find its port (on Linux `/dev/ttyACM0`).
5. Save what is on the Tab5 now, because the next step replaces it (a few minutes, 16 MB):

   ```bash
   esptool --chip esp32p4 -p /dev/ttyACM0 -b 921600 read-flash 0 ALL my-tab5.bin
   ```

6. Build and install:

   ```bash
   idf.py -p /dev/ttyACM0 flash monitor
   ```

   The first build downloads libraries and takes a few minutes. Afterwards the Tab5's screen shows
   a `tab5 >` prompt. `Ctrl+]` leaves the monitor.

**Step 6 replaces M5Stack's software on the Tab5**; step 5 is how you get it back. If the Tab5
doesn't respond to flashing, the [guide](docs/getting-started.md#if-flashing-fails-download-mode) explains download mode.

## First steps

On the Tab5, with the keyboard attached. Each line is typed at the `tab5 >` prompt and sent with Enter:

```text
tab5 > wifi                                  choose a network
tab5 > tz EST5EDT,M3.2.0,M11.1.0             your time zone; until then the clock shows UTC
tab5 > key                                   this Tab5's public key: add it to the server
tab5 > ssh me@pc.local                       connect
```

On the first connection you see the server's key fingerprint and decide
whether to trust it. To log in without a password, add the line that `key` prints to
`~/.ssh/authorized_keys` on the server. [docs/using.md](docs/using.md) explains
each step, and the Wi-Fi, the clock, WireGuard, the passphrase and Claude Code.

| Command | What it does |
|---|---|
| `ssh user@host[:port]` | open a session; after `host add pc me@pc.local`, just `ssh pc` |
| `host` | list, add and remove saved hosts; `host pin` ties a server to one key |
| `key` | this Tab5's public key; `key new` makes a new one |
| `forget-host host` | accept a server's new identity, after its key has changed |
| `auto pc` | connect to the saved host `pc` at startup and after a drop; `auto off` stops that |
| `claude user@host [folder]` | Claude Code on that computer; after the first time just `claude` |
| `voice pc` | in sessions to `pc`, hold Ctrl+Space to talk to Claude Code there; `voice off` stops that |
| `passphrase set` | protect the SSH and WireGuard keys with a passphrase; `passphrase off` removes it |
| `lock` | lock now; `lock after 15` (the default) or `lock after off` for locking by itself |
| `usb keys off` | only the real keyboard can type, not a computer on the USB cable |
| `wifi` | Wi-Fi settings |
| `vpn` | the WireGuard tunnel |
| `update` | install a new version over the network: [docs/updates.md](docs/updates.md) |
| `ping`, `info`, `date`, `tz` | network and machine |
| `font +`, `font -`, `flip` | text size, picture upside down |
| `clear`, `restart` | empty the screen; start again |
| `keys`, `help` | special keys, all commands |

### Special keys

| Keys | |
|---|---|
| Aa | hold: Shift; tap: one capital; double tap: caps lock |
| Sym | the symbol at the top right of a key |
| Sym + 1 … 0, -, + | F1 … F12 |
| Sym + arrows | Page Up, Page Down, Home, End |
| Sym + Backspace | Insert |
| Sym + Aa + up/down | scroll back through earlier text |
| Ctrl + Alt + `+` / `-` | text size |
| Ctrl + Alt + up/down | brightness |
| Ctrl + Alt + Del | drop the SSH connection |
| Alt + Enter | new line without sending (Claude Code) |
| Ctrl + Space, held | talk to Claude Code, in sessions to the `voice` host |

## If you lose the Tab5

The Wi-Fi passwords, the saved hosts and, unless you have set a
[passphrase](docs/using.md#5-the-passphrase), the SSH and WireGuard keys are stored **without
encryption**. Anyone who has the board and a USB cable can read them. While it
is switched on and unlocked, the passphrase doesn't help either: `lock` locks it at once,
and it locks itself after 15 minutes without a key press. And if you get
it back, don't type the passphrase before you have installed the software again
over USB: it could have been replaced by one that listens.

Remove its line from `authorized_keys` on every server and its peer from the WireGuard
hub, and change the Wi-Fi password. SSH passwords are never stored.

## More

- [docs/getting-started.md](docs/getting-started.md): from an empty computer to a working Tab5.
- [docs/using.md](docs/using.md): the keyboard, Wi-Fi, SSH, the clock, WireGuard, the passphrase, Claude Code.
- [docs/updates.md](docs/updates.md): installing new versions over the network.
- [docs/troubleshooting.md](docs/troubleshooting.md): what the Tab5 prints when something is wrong, and what to do.
- [docs/how-it-works.md](docs/how-it-works.md): which file does what, for developers.
- [docs/debugging.md](docs/debugging.md): the log, crashes, and a debugger on the Tab5.
- [docs/roadmap.md](docs/roadmap.md): what is planned for the next year, and what is not.
- [docs/security.md](docs/security.md): what you can and can't expect from the Tab5's security.
- [docs/threat-model.md](docs/threat-model.md): who could attack the Tab5, from where, what stops them, and what remains.
- [docs/governance.md](docs/governance.md): who decides, and who does what.
- [SECURITY.md](SECURITY.md): reporting a vulnerability.
- [CONTRIBUTING.md](CONTRIBUTING.md): how to help, and [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).
- [CHANGELOG.md](CHANGELOG.md): what changed.

## Tests

The terminal, keymap, renderer, SSH client, passphrase and signature check are plain C and run on a
Linux computer without the board. They need `gcc`, OpenSSL (3.5 or later for `test/update.sh`) and libsodium (`libsodium23`), and
[uv](https://docs.astral.sh/uv/) for `shot`; the checks that use libsodium's headers need a firmware build
first, which downloads them. `test/ssh.sh` also needs an SSH server and libssh's headers:
on Debian or Ubuntu, `sudo apt install openssh-server libssh-dev libsodium-dev`.

```bash
test/run.sh                                  # keys, terminal, console, touch, Wi-Fi, ping, clock, settings, screen
test/run.sh fuzz                             # hostile terminal output, with memory checks
test/fuzz.sh                                 # libFuzzer: terminal, manifest, clock, ... (needs clang)
test/update.sh                               # which updates are accepted and installed; the tunnel; the start-up order (after a build)
test/vault.sh                                # the passphrase (after a build)
test/mldsa.sh                                # the ML-DSA-65 signature check (downloads test vectors once)
test/ssh.sh                                  # the SSH client against a real sshd
SECS=3 test/run.sh shot vim.png vim README.md   # any program, as the Tab5 would show it
test/deck.py 'info\r'                        # type on a real Tab5 over USB and print its screen
```

## Checks before a commit

`.pre-commit-config.yaml` lists the checks (secrets, GitHub workflows, shell, Python, C, the fast
unit tests, the site). Nothing is installed system-wide:

```bash
uvx pre-commit install          # once per clone
uvx pre-commit run --all-files  # everything, without committing
```

The slow tests run before a push. A word list of names that must not appear in a commit can live
outside the repository, in `~/.config/tab5/private-words`.

## Licence

[MIT](LICENSE), with some parts under other licences: see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). The firmware you build contains
libssh (LGPL-2.1); read the note there before passing on a ready-made image.

This project is not connected with M5Stack, Espressif or Anthropic.
