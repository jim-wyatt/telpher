# Cyberdeck

A console and SSH client for the [M5Stack Tab5](https://docs.m5stack.com/en/core/Tab5)
with its [keyboard](https://docs.m5stack.com/en/tab5/Tab5_Keyboard). Its terminal
is good enough for vim, tmux, htop and Claude Code, running on a computer you
reach over Wi-Fi, if you like through a built-in WireGuard tunnel.

![vim with coloured source code, as the Tab5 shows it](docs/screen.png)

- **SSH** with a key or a password, server key checking, and automatic
  reconnection to one saved host.
- **Terminal** with true colour, 1000 lines of history and three text sizes
  (up to 128 × 35 characters).
- **Wi-Fi settings screen**; remembers 8 networks.
- **WireGuard**, so that a computer at home is reachable from any network.
- **Passphrase at startup**, if you want one: it encrypts the SSH and WireGuard
  keys, so that a lost Tab5 doesn't give them away.
- **Updates over the network**, signed with a key of your own. A version that
  doesn't work is undone by itself.

## What you need

- An M5Stack Tab5 and the Tab5 Keyboard. There is **no on-screen keyboard**; without
  the Tab5 Keyboard you can only type from a computer over USB.
- A computer with [ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/get-started/)
  **v6.1.1**, on Linux or on Windows with WSL. There are no ready-made downloads.

It has been tested on one Tab5 only: the version with the ST7121 display, an
ESP32-P4 revision 1.3, and the Wi-Fi chip's factory firmware (1.4.1). Others
may work; please say so in an issue, whether it did or not.

## Install

**1. ESP-IDF**, if you don't have it:

```bash
mkdir -p ~/esp && cd ~/esp
git clone -b v6.1.1 --recursive https://github.com/espressif/esp-idf.git
cd esp-idf && ./install.sh esp32p4
```

In every new terminal, load it with `. ~/esp/esp-idf/export.sh`.

**2. Connect** the Tab5's USB-C port. It appears as `/dev/ttyACM0`. If you get
"permission denied", run `sudo usermod -aG dialout $USER` and log in again.
With WSL, pass it on from Windows first, using
[usbipd-win](https://github.com/dorssel/usbipd-win): `usbipd list`, then
`usbipd bind --busid 1-1` (once, as administrator) and
`usbipd attach --wsl --busid 1-1 --auto-attach`, with your own bus number.

**3. Back up what is on the Tab5.** Installing replaces M5Stack's software.
This saves all of it, including any Wi-Fi password it holds:

```bash
esptool --chip esp32p4 -p /dev/ttyACM0 -b 921600 read-flash 0 ALL my-tab5.bin
```

To go back one day: `esptool --chip esp32p4 -p /dev/ttyACM0 -b 921600 write-flash 0 my-tab5.bin`.

**4. Build and install**, in this repository's folder. The first build downloads
the libraries and takes a few minutes.

```bash
idf.py -p /dev/ttyACM0 flash monitor
```

`Ctrl+]` ends the monitor. Keys typed there arrive on the Tab5 as well.

If the Tab5 doesn't respond to flashing, put it into download mode: turn it off
(double-click the power button), connect USB, then hold the power button for
about 2 seconds, until the green light blinks quickly.

## First steps

```text
tab5 > wifi                                  choose a network
tab5 > tz EST5EDT,M3.2.0,M11.1.0             your time zone; until then the clock shows UTC
tab5 > ssh me@pc.local                   connect
```

On the first connection you see the server's key fingerprint and decide
whether to trust it. To log in without a password, type `key` and add the line
it prints to `~/.ssh/authorized_keys` on the server.

| Command | What it does |
|---|---|
| `ssh user@host[:port]` | open a session; after `host add pc me@pc.local`, just `ssh pc` |
| `host` | list, add and remove saved hosts |
| `key` | this Tab5's public key |
| `forget-host host` | accept a server's new identity, after its key has changed |
| `auto pc` | connect to the saved host `pc` at startup and after a drop; `auto off` stops that |
| `claude user@host [folder]` | Claude Code on that computer; after the first time just `claude` |
| `passphrase set` | protect the SSH and WireGuard keys with a passphrase |
| `wifi` | Wi-Fi settings |
| `vpn` | the WireGuard tunnel |
| `update` | install a new version over the network: [docs/updates.md](docs/updates.md) |
| `ping`, `info`, `date`, `tz` | network and machine |
| `font +`, `font -`, `flip` | text size, picture upside down |
| `clear`, `restart` | empty the screen; start again |
| `keys`, `help` | special keys, all commands |

### The bottom row

Left: where you are (`tab5`, or `ssh user@name` with the name you typed). Middle: Shift, Ctrl, Alt, Sym, or how far you have scrolled back. Right: `VPN` (green when the tunnel is up), the signal bars and name of the Wi-Fi, the battery (`+` while charging, red below 15%), and the time with its zone (`UTC` until you set one with `tz`; `--:--` until the network has told the time). `locked` means the keys wait for your passphrase, and `trial` that a new version has not yet proved itself. When the row is full, names are shortened with `…` and the zone and marks go first.

### Special keys

| Keys | |
|---|---|
| Aa | hold: Shift; tap: one capital; double tap: caps lock |
| Sym | the symbol at the top right of a key |
| Sym + 1 … 0, -, + | F1 … F12 |
| Sym + arrows | Page Up, Page Down, Home, End |
| Sym + Aa + up/down | scroll back through earlier text |
| Ctrl + Alt + `+` / `-` | text size |
| Ctrl + Alt + up/down | brightness |
| Ctrl + Alt + Del | drop the SSH connection |
| Alt + Enter | new line without sending (Claude Code) |

### Wi-Fi

In the `wifi` screen, Enter connects, F forgets a network, H joins a hidden
one, R scans again and Esc leaves. The Tab5 has a 2.4 GHz radio only: a network
that is 5 GHz only never shows up.

### The clock

The Tab5 takes the time from the internet and keeps it in its clock chip, which
has a battery of its own. Nobody vouches for that time, and a hostile Wi-Fi
could send a wrong one; a time in the future would make the WireGuard hub
refuse the Tab5 later. So the Tab5 never takes a time from before its app was
built, and it moves a clock that already has the time by one day at most. If
the network's time is further off, the console says so once, and `date` shows
both times and asks whether to take the network's.

### WireGuard

You need a WireGuard server (a "hub") that you control. `vpn` shows this Tab5's
public key: add it on the hub as a peer with an address of its own, for example
`192.0.2.20/32`. Then tell the Tab5 its address, the hub's public key, where the
hub is, and which network to reach through it:

```text
tab5 > vpn set 192.0.2.20 <the hub's public key> hub.example.com:51820 192.0.2.0/24
tab5 > ping 192.0.2.1
tab5 > host add home me@192.0.2.1
tab5 > auto home
```

Only that network goes through the tunnel. `auto` waits for the Wi-Fi and, if
the host is behind it, for the tunnel. After a drop it tries again in
2 seconds, then less and less often, up to about every 30. Any key stops it while it
waits. A session that ends without an error, such as `exit` after a command
that worked, returns to the console. One that ends with an error counts as a
drop: `exit` after a failed command, too, and so does a program like Claude
Code that the server restarts. Then a key at the "Connecting" line takes you
to the console.

### Passphrase

`passphrase set` encrypts this Tab5's SSH and WireGuard private keys. From then
on it asks for the passphrase at every start, before `auto` connects. Ctrl+C
skips it: the console works, and the question comes back when a key is needed.
`passphrase off` removes it again.

Choose a good one, for example five random words: somebody who has the Tab5 can
copy the encrypted keys and try passphrases on a fast computer. Nobody can
recover it. If you forget it, `passphrase forget` deletes the keys, and you add
the new ones to your servers and the hub.

### Claude Code

[Claude Code](https://claude.com/claude-code) needs a full computer, so `claude`
connects to one over SSH and starts it there. That computer needs an SSH
server, Claude Code, and ideally tmux: then the session goes on when the Tab5
loses its connection, and the next `claude` continues where you were.

If that computer is Windows with WSL in "mirrored" network mode, its firewall
blocks connections to WSL until you allow the port, in PowerShell as
administrator:

```powershell
New-NetFirewallHyperVRule -Name tab5-ssh -DisplayName "SSH from the Tab5" -Direction Inbound `
  -VMCreatorId '{40E0AC32-46A5-438A-A0B2-2B479E8F2E90}' -Protocol TCP -LocalPorts 22 `
  -RemoteAddresses <the Tab5's address>
```

## If you lose the Tab5

The Wi-Fi passwords, the saved hosts and, unless you have set a
[passphrase](#passphrase), the SSH and WireGuard keys are stored **without
encryption**. Anyone who has the board and a USB cable can read them. While it
is switched on and unlocked, the passphrase doesn't help either. And if you get
it back, don't type the passphrase before you have installed the software again
over USB: it could have been replaced by one that listens.

Remove its line from `authorized_keys` on every server and its peer from the WireGuard
hub, and change the Wi-Fi password. SSH passwords are never stored.

## How it works

[docs/how-it-works.md](docs/how-it-works.md) explains the keyboard, the drawing,
SSH and the tunnel, and which file does what.

## Tests

The terminal, keymap, renderer, SSH client and signature check are plain C and
run on a Linux computer without the board:

```bash
test/run.sh                                  # keymap, key encoding, terminal
test/run.sh fuzz                             # hostile terminal output, with memory checks
test/update.sh                               # which updates are accepted (after a build; needs libsodium)
test/vault.sh                                # the passphrase (after a build; needs libsodium)
test/ssh.sh                                  # the SSH client against a real sshd (see the script)
SECS=3 test/run.sh shot vim.png vim README.md   # any program, as the Tab5 would show it
test/deck.py 'info\r'                        # type on a real Tab5 over USB and print its screen
```

## Checks before a commit

`.pre-commit-config.yaml` lists the checks: secrets (gitleaks), GitHub workflows
(actionlint, zizmor), shell (shellcheck), Python (ruff), C (cppcheck), the fast unit tests
and the site check. A normal commit takes a few seconds. Nothing is installed system-wide:

```bash
uvx pre-commit install          # once per clone: commit, commit message and push hooks
uvx pre-commit run --all-files  # everything, without committing
uvx pre-commit run --hook-stage pre-push --all-files   # the slow tests too
```

The first run downloads and builds the tools; after that it works offline.
Before a push the slow tests run (fuzz, `test/update.sh`, `test/vault.sh`,
`test/ssh.sh`), each only if the files it covers changed.

Optional: a list of words that must not appear in a commit (names, addresses), one per
line, in `~/.config/tab5/private-words` (or the file named in `TAB5_PRIVATE_WORDS`). The
list stays outside the repository, and the check never prints the word it found.
Without the list the check is skipped.

## Licence

[MIT](LICENSE), with some parts under other licences: see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). The firmware you build contains
libssh (LGPL-2.1); read the note there before passing on a ready-made image.

This project is not connected with M5Stack, Espressif or Anthropic.
