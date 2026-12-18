# How it works

| File | Job |
|---|---|
| `main/term.c` | the terminal: libvterm, 1000 lines of history, key encoding |
| `main/render.c` | one character cell → frame-buffer pixels |
| `main/keymap.c` | key positions → characters and special keys |
| `main/screen.c` | panel, 60 Hz drawing task, status bar |
| `main/statusbar.c` | what goes where in the bottom row, and what is dropped or shortened when it is full (tested on the PC) |
| `main/keyboard.c` | the I2C keyboard (can be plugged in at any time) and typing over USB |
| `main/shell.c`, `main/ping.c` | line editor, history, commands |
| `main/ssh.c` | the SSH client |
| `main/vpn.c` | the WireGuard tunnel |
| `main/vault.c` | the SSH and WireGuard private keys, behind a passphrase if there is one |
| `main/update.c`, `main/manifest.c` | updates: download and trial; signature check |
| `main/net.c`, `main/wifi_ui.c` | Wi-Fi and network time; the Wi-Fi settings screen |
| `main/clock_rule.c` | which network time the clock may take |
| `main/board.c` | battery, clock, settings in flash (NVS) |
| `main/fonts/` | character bitmaps from DejaVu Sans Mono (`tools/make_term_font.py`) |
| `components/libvterm/` | the terminal emulator core from Neovim, with some memory bugs fixed |
| `components/argon2/` | builds the part of libsodium that turns a passphrase into a key |
| `components/c6_sdio_fix/`, `bootloader_components/` | workarounds for this board, explained in the files |

## Hardware

| Part | Details |
|---|---|
| Tab5 Keyboard | STM32F030 on its own I2C bus: SDA GPIO0, SCL GPIO1, address 0x6D; interrupt GPIO50 (low = events waiting) |
| Display | 720 × 1280 MIPI-DSI panel used in landscape; frame buffer in PSRAM |
| ESP32-C6 | Wi-Fi over SDIO (ESP-Hosted) |
| INA226, RX8130CE | battery level; clock |

## Keyboard

The keyboard's firmware can send ready-made characters, but then there are no
release events (so holding a key can't repeat), and its HID mode loses Ctrl on
symbol keys. In its "normal" mode each press and release is one byte (pressed,
row, column), and `keymap.c` does the rest.

## Screen

The keyboard turns the portrait panel on its side. Instead of drawing a
landscape picture and rotating it, every glyph is stored and drawn by column:
one landscape column is a run of neighbouring pixels in the frame buffer. The
drawing task compares the terminal's cells with what is on the glass and draws
only the differences. A full redraw takes about 10 ms. The CPU writes through
its cache, so `esp_cache_msync()` pushes the changed lines out to PSRAM, where
the display hardware reads them.

Writing to flash, as an update does, stops all code that runs from flash for a
moment. The display's interrupt must go on regardless, or the panel flashes
cyan: `CONFIG_LCD_DSI_ISR_CACHE_SAFE`.

## SSH

- **Identity.** The server's key is saved on the first connection, after you
  said yes. If it ever changes, the client refuses to connect until you type
  `forget-host`.
- **Login.** This board's Ed25519 key first (made the first time you type
  `key`), then a password.
- **Stack.** The key exchange includes a post-quantum part (ML-KEM) that needs
  about 40 KB of stack, so the shell task has 80 KB.

## WireGuard

The Tab5 calls the hub over UDP and sends a small packet every 25 seconds to
keep the way back open, so no router needs an open port for it. Handshakes
carry the time, so the tunnel waits until the clock is set.

Three settings are easy to miss. Without them the tunnel connects but carries
nothing, or the board crashes:

- **Room for a second address range.** The library allows one per peer by
  default and uses it for the Tab5's own address. `CMakeLists.txt` sets
  `CONFIG_WIREGUARD_MAX_SRC_IPS=4`, so the hub's network fits too.
- **PPP support switched on**, although nothing uses PPP. ESP-IDF otherwise
  keeps a pointer where WireGuard keeps its own data, and mistakes one for the
  other ("Load access fault").
- **A 12 KB stack for the TCP/IP task**, which does the encryption.

## Time

`net.c` asks pool.ntp.org for the time every hour. NTP is not authenticated,
and a time in the future would do lasting harm: the hub remembers the newest
handshake time it has seen and refuses older ones until its tunnel is reset.
ESP-IDF's SNTP client sets the clock in `sntp_sync_time()`, a weak function
that `net.c` replaces, so every answer passes `clock_rule.c` first:

- Nothing earlier than the build of the running app. That is its version: the
  UTC time when the build was configured, or when `tools/publish.py` began.
- If the clock already had the time (the clock chip kept it, or an earlier
  answer set it), one day at most. That is measured from the time trusted
  last plus how long the Tab5 has run since, so that small steps can't add up.
- Anything further only after you said yes to it in `date`.

## Passphrase

The keys are encrypted (ChaCha20-Poly1305) with a random data key, and that one
with a key made from the passphrase. Changing the passphrase therefore rewrites
one setting only, and a power cut can't lose the keys. Argon2id makes the key
from the passphrase: it has to fill 16 MB of memory twice, which takes the
Tab5 two seconds and makes every guess expensive for an attacker too.

Deleting a setting normally only marks it as deleted, and it stays readable in
the flash. Settings are therefore opened with `NVS_READWRITE_PURGE`, which
overwrites old values, and `passphrase set` also overwrites what was left behind
before.

This is not the ESP32's own flash encryption, which can't be undone and would
make installing over USB difficult. So it doesn't stop somebody from installing
other software on the Tab5.

## Further reading

- [Tab5 Keyboard firmware and protocol](https://github.com/m5stack/M5Tab5-Keyboard-Internal-FW)
- [libssh tutorial](https://api.libssh.org/stable/libssh_tutorial.html)
- [XTerm control sequences](https://invisible-island.net/xterm/ctlseqs/ctlseqs.html)
