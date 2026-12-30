# How it works

For developers. Which file does what, and why some things are the way they are. If you only want to
use the Tab5, you need [getting-started.md](getting-started.md) and [using.md](using.md).

The code is C for **ESP-IDF** (Espressif's development kit, which brings FreeRTOS, the network stack and the
build tool `idf.py`) on the Tab5's ESP32-P4 chip. Libraries come from the ESP Component Registry
([main/idf_component.yml](../main/idf_component.yml)): M5Stack's board support, libssh, WireGuard and the
Wi-Fi link to the ESP32-C6.

| File | Job |
|---|---|
| `main/term.c` | the terminal: libvterm, 1000 lines of history, key encoding, the "needs you" mark (OSC 9 / 777, the bell), mouse-wheel turns |
| `main/main.c`, `main/app.h` | where the app starts (`app_main()`, which starts the tasks), and the map of what each file offers the others |
| `main/render.c` | one character cell → frame-buffer pixels |
| `main/keymap.c` | key positions → characters and special keys; whether Ctrl+Space is held (push-to-talk) |
| `main/screen.c` | panel, 60 Hz drawing task, status bar, lock screen (tested on the PC, with stand-ins for ESP-IDF and a frame buffer in memory) |
| `main/statusbar.c` | what goes where in the bottom row, and what is dropped or shortened when it is full (tested on the PC) |
| `main/keyboard.c`, `main/usbkeys.c` | the I2C keyboard (can be plugged in at any time) and typing over USB; what the bytes typed over USB mean (both tested on the PC; `keyboard.c` with stand-ins for ESP-IDF, a fake keyboard and a fake USB cable) |
| `main/touch.c`, `main/gesture.c` | the touch panel: drag to scroll the history, tap to go back; what a touch means (both tested on the PC) |
| `main/shell.c`, `main/ping.c` | line editor, history, commands (both tested on the PC, with stand-ins for ESP-IDF from `test/stubs`) |
| `main/target.h` | `user@host:port` taken apart (tested on the PC and fuzzed: `test/libfuzzer/target.c`) |
| `main/Kconfig.projbuild` | the app's build options for `idf.py menuconfig` (only the time zone shown until `tz` saves one) |
| `main/ssh.c` | the SSH client; in sessions to the `voice` host also the second channel for push-to-talk |
| `main/voice.c`, `main/talk.c` | push-to-talk: the microphones (ES7210 chip, read over I2S into a ring of half a second); when meta+k goes out and when talking ends (`talk.c`, tested on the PC) |
| `main/vpn.c` | the WireGuard tunnel |
| `main/vault.c` | the SSH and WireGuard private keys and the WireGuard preshared key, behind a passphrase if there is one |
| `main/update.c`, `main/manifest.c`, `main/trial_rule.h` | updates: download and trial (a new version is kept only once it has worked); the check of the two signatures; which failures count against a new version (all tested on the PC; `update.c` with stand-ins for ESP-IDF and a fake flash) |
| `main/net.c`, `main/ssid.h`, `main/wifi_ui.c` | Wi-Fi and network time; which network names are fit to show (fuzzed against Unicode's table); the Wi-Fi settings screen (all tested on the PC) |
| `main/clock_rule.c` | which network time the clock may take |
| `main/battery_rule.c` | the battery percent and the `+` from the INA226's volts and amps (tested on the PC): the volts are corrected for the current, then read against the resting voltage of two Li-ion cells; on a charger a tapered current near the top means 100% |
| `main/board.c` | battery, clock, settings in flash (NVS: ESP-IDF's key-value store in its own flash area); tested on the PC, with a fake NVS that can fail in each of the ways the real one can |
| `main/fonts/` | character bitmaps from DejaVu Sans Mono (`tools/make_term_font.py`) |
| `components/libvterm/` | the terminal emulator core from Neovim, with some memory bugs fixed |
| `components/argon2/` | builds the part of libsodium that turns a passphrase into a key |
| `components/mldsa/` | checks ML-DSA-65 signatures: mldsa-native, unchanged, behind one function (`mldsa65_verify()`). `manifest.c` checks the second signature on updates with it ([design-update-pq.md](design-update-pq.md)) |
| `components/ina226/` | driver for the INA226 chip that measures the battery's voltage and current (address 0x41); its own README has the API |
| `components/rx8130/` | driver for the RX8130CE clock chip (address 0x32), which keeps the time with its own battery; its own README has the API. `rx8130_decode.c` checks the time it holds (tested on the PC) |
| `components/c6_sdio_fix/`, `bootloader_components/` | workarounds for this board, explained in the files |
| `tools/publish.py` | builds, signs and uploads an update ([updates.md](updates.md)) |
| `test/` | tests that run on a PC; see the README |
| `site/` | the project's web page, built from the README by `site/build.py` |

## Reading the code

Every file starts with a comment that says what it is for and which files it works with. If you are
new to embedded devices, this order works well:

1. [main/main.c](../main/main.c): what starts, and in which order. Then [main/app.h](../main/app.h),
   the map of what each file offers the others.
2. [main/shell.c](../main/shell.c): the console you type into. Most commands lead from here to the rest.
3. [main/term.h](../main/term.h), then `term.c`, `screen.c` and `render.c`: how text gets onto the screen.
4. [main/keyboard.c](../main/keyboard.c) and `keymap.c`: how keys get in.
5. [main/net.c](../main/net.c), `ssh.c` and `vpn.c`: the network.
6. [main/vault.c](../main/vault.c), `update.c` and `manifest.c`: the keys and the updates. The sections
   below say why they work the way they do.
7. [test/host_test.c](../test/host_test.c): how the plain C files are tested on a PC.

Words you will meet, and where the code explains them:

| Word | In short | Explained in |
|---|---|---|
| component | a folder that ESP-IDF builds as one library | `main/CMakeLists.txt` |
| Kconfig, menuconfig, sdkconfig | build-time options, the menu to set them, and the file that keeps them | `main/Kconfig.projbuild`, `CMakeLists.txt` |
| FreeRTOS task | a thread with its own fixed-size stack and a priority | `main/main.c`, `screen_start()` in `main/screen.c` |
| queue, mutex, event group | how tasks hand over data, take turns and wait for each other | `main/keyboard.c`, `main/screen.c`, `main/net.c` |
| tick | FreeRTOS's unit of time, 1 ms here (`pdMS_TO_TICKS`) | `keys_get()` in `main/keyboard.c` |
| `esp_err_t`, `ESP_ERROR_CHECK` | ESP-IDF's error codes, and stopping on the ones nothing can work without | `board_init()` in `main/board.c` |
| NVS | the settings store in flash | "Settings" in `main/board.c` |
| PSRAM, internal RAM, cache, DMA | the big slow memory, the small fast one, and why the screen needs `esp_cache_msync()` | `main/screen.c` |
| frame buffer, RGB565 | the memory the display shows, 16 bits per pixel | `main/render.h` |
| I2C, GPIO, register | the bus to small chips, the processor's pins, and the values inside a chip | `main/keyboard.c`, `components/ina226/include/ina226.h` |
| interrupt, polling | being told at once, or looking now and then | `keyboard_task()` in `main/keyboard.c` |
| ESP32-C6, SDIO, ESP-Hosted | the second chip that does the Wi-Fi, and how the ESP32-P4 talks to it | `main/net.c`, `components/c6_sdio_fix` |
| partition, OTA slot, bootloader, rollback | how the flash is divided, and how a broken update is undone | `main/update.c` |
| eFuse | bits in the chip that can be set once and never cleared. The ESP32's flash encryption is switched on with them, which is why it can't be undone | "Passphrase" below |
| weak function, SNTP | how `net.c` gets to judge every network time | `main/net.c`, `main/clock_rule.h` |
| Argon2id, ChaCha20-Poly1305 | passphrase to key, and encryption that notices any change | `main/vault.c` |
| Ed25519, ML-DSA, SHA-256 | signatures (ML-DSA also against quantum computers) and fingerprints of data | `main/manifest.c`, `tools/publish.py` |
| host key, fingerprint, pinning | how the SSH client knows it talks to the right server | `main/ssh.c` |
| WireGuard, lwIP | the tunnel, and the TCP/IP stack it runs in | `main/vpn.c` |
| AddressSanitizer, fuzzing | how the PC tests catch memory errors and hostile input | `test/fuzz.c`, `test/run.sh` |

## Hardware

| Part | Details |
|---|---|
| Tab5 Keyboard | STM32F030 on its own I2C bus: SDA GPIO0, SCL GPIO1, address 0x6D; interrupt GPIO50 (low = events waiting) |
| Display | 720 × 1280 MIPI-DSI panel used in landscape; frame buffer in PSRAM |
| Touch | on the internal I2C bus: ST7123 or ST712x (address 0x55) on newer boards, GT911 (0x14) on the first; polled through the BSP's `bsp_touch_new()` and `esp_lcd_touch` |
| ESP32-C6 | Wi-Fi over SDIO (ESP-Hosted) |
| INA226, RX8130CE | battery level (`components/ina226`); clock (`components/rx8130`) |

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
only the differences. A full redraw takes about 10 ms. The CPU's writes stay
in its cache for a while, so `esp_cache_msync()` pushes the changed lines out to
PSRAM, where the display hardware reads them.

Writing to flash, as an update does, stops all code that runs from flash for a
moment. The display's interrupt must go on regardless, or the panel flashes
cyan: `CONFIG_LCD_DSI_ISR_CACHE_SAFE`.

## Touch

`touch.c` reads the panel 50 times a second while a finger is on it and 20 times when not, in a
task of its own (3 KB of stack), so a slow or stuck touch controller holds up nothing else.
`gesture.c` turns the readings into whole lines: the panel's portrait coordinates go through
the same mapping as `render.c` (also flipped), and every character height the finger travels is
one line. In a full-screen program that asked for mouse reports (tmux with `mouse on`, vim with
`mouse=a`), `term_scroll_at()` turns those lines into mouse-wheel turns at the cell where the drag
began; that is all touch ever sends to a session. It is not counted by `keys_idle_ms()`, so it
can't keep the Tab5 from locking itself.
can't keep the Tab5 from locking itself. Every key that reaches the key queue is counted: also keys typed over
USB and the repeats of a key held down (`usb keys off` stops the USB ones).

## "Needs you": OSC 9, OSC 777 and the bell

Other terminals turn `ESC ] 9 ; text ESC \` (and OSC 777) into a desktop notification. `term.c`
takes them as a signal only: libvterm hands the text over in pieces, and the handler looks at
nothing but the number and whether the sequence has ended. The text is never stored, shown or
answered. A request puts the mark on at most once a second (a flood from a server changes
nothing more), and any key that goes to the session, or its end (`term_reset()`), takes it off.
The bell (BEL) counts too, but only after 2 s without a key to the session (`BELL_QUIET_MS`):
shells and vim ring it while you type, and that is no request.

## SSH

- **Identity.** The server's key is saved on the first connection, after you
  said yes. If it ever changes, the client refuses to connect until you type
  `forget-host`. `host pin` ties a server to one key you give in advance
  (settings group `sshpins`): then there is no first-use question, only that
  key type is offered to the server, any other key is refused, and
  `forget-host` doesn't change that; `host unpin` does. Both are saved under a
  short hash of host:port, with host:port in the value, and an entry is used,
  replaced or removed only for the host:port it names. `host known` lists
  both groups, each value shown like text from a server (`harmless()`), since
  whoever had the Tab5 could have changed the flash.
- **Login.** This board's Ed25519 key first (made the first time you type
  `key`), then a password, or keyboard-interactive if the server offers that instead.
- **Stack.** The key exchange includes a post-quantum part (ML-KEM) that needs
  about 40 KB of stack, so the shell task has 80 KB.
- **What is offered.** Key exchanges with elliptic curves only (ML-KEM with
  Curve25519, Curve25519, NIST P-384): no Diffie-Hellman over large primes,
  which a server could choose to keep the Tab5 busy for seconds. Server keys
  Ed25519, ECDSA or RSA with SHA-2: no certificates, no RSA with SHA-1.
  Ciphers ChaCha20-Poly1305, AES-GCM or AES-CTR, MACs HMAC with SHA-2: written
  out, so that a newer libssh can't offer more.
- **Nothing it didn't ask for.** A server can ask the client to open channels
  (forwarded ports, X11, an agent). The client refuses each at once; libssh
  would otherwise keep them, unanswered, until the session ends.

## WireGuard

The Tab5 calls the hub (the WireGuard server you run) over UDP and sends a small packet every 25 seconds to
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
  UTC time of the last commit, or when `tools/publish.py` began.
- If the clock had no time yet (the first start, or the clock chip lost it),
  up to 30 days after that build.
- If the clock already had the time (the clock chip kept it, or an earlier
  answer set it), one day at most. That is measured from the time trusted at
  the start plus how long the Tab5 has run since, so that small steps can't
  add up. The clock chip keeps what the network set, so `net.c` also saves how
  far the network has moved it in all (setting `cyberdeck/clockmoved`): that,
  too, stays within a day, or a hostile network could add a day at every start.
  It begins again at zero when the clock starts from nothing or you say yes in
  `date`. If it can't be saved (the settings memory is full), the clock chip
  is not set either: the next start begins from the time it kept.
- Anything further only after you said yes to it in `date`.

The SNTP client itself only takes an answer from the server it asked that
repeats the time it sent with the question (lwIP's `SNTP_CHECK_RESPONSE` 2,
set in `main/CMakeLists.txt`). Without that, anyone on the same Wi-Fi could
send a time without even seeing the question.

## Passphrase

The keys are encrypted (ChaCha20-Poly1305) with a random data key, and that one
with a key made from the passphrase. Changing the passphrase therefore rewrites
one setting only, and a power cut can't lose the keys. Argon2id makes the key
from the passphrase: it has to fill 16 MB of memory three times, which takes the
Tab5 about three seconds and makes every guess expensive for an attacker too.

Deleting a setting normally only marks it as deleted, and it stays readable in
the flash. Settings are therefore opened with `NVS_READWRITE_PURGE`, which
overwrites old values, and `passphrase set` also overwrites what was left behind
before.

`passphrase off` can't write all the keys back and delete the lock in one step.
So it first writes the data key, readable, as `vault/off`: with that one write
the passphrase is gone. Then come the keys, and the lock is deleted. If the power
goes in between, the next start finds `vault/off` and finishes (`settle()` in
`vault.c`); if the flash is full, it undoes everything instead, and the
passphrase stays.

`passphrase set` has the same trouble the other way round: the lock is written
before the readable keys are deleted, or a power cut could lose them. So just
before the lock it writes `vault/on`, which says that every key is there
encrypted. If the power goes after the lock, the next start finds the note and
deletes the readable keys, without waiting for the passphrase.

`passphrase forget` deletes the saved hosts and the other settings that say whom
the Tab5 trusts first, and the passphrase last. Whoever pulls the plug in the
middle finds the passphrase still there.

This is not the ESP32's own flash encryption, which can't be undone and would
make installing over USB difficult. So it doesn't stop somebody from installing
other software on the Tab5.

## Further reading

- [Tab5 Keyboard firmware and protocol](https://github.com/m5stack/M5Tab5-Keyboard-Internal-FW)
- [libssh tutorial](https://api.libssh.org/stable/libssh_tutorial.html)
- [XTerm control sequences](https://invisible-island.net/xterm/ctlseqs/ctlseqs.html)
