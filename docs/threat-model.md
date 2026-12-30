# Threat model and assurance case

Who could attack a Tab5 that runs Telpher, from where, what in the code stops
them, and what is left. It is written for people who review or change the code,
and for users who want to know how far the promises in
[security.md](security.md) go. You don't need to know embedded devices to read
it: words such as NVS or SDIO are explained in [how-it-works.md](how-it-works.md).

The second half is the *assurance case*: the argument that the design follows
known secure design principles, and that the usual mistakes of C code have been
dealt with, each with the place in the code and the test that shows it.

Telpher is **experimental** and has been tested on one Tab5. Every statement
below was checked against the code at the time of the last review (see the
end). If one is wrong, that is a bug: please report it, privately if it is a
vulnerability ([SECURITY.md](../SECURITY.md)).

## 1. The system in short

- The **ESP32-P4** is the main processor. It runs this firmware: the console,
  the terminal, the SSH client, WireGuard, the passphrase vault and updates.
- The **ESP32-C6** is a second chip that does the Wi-Fi. It runs Espressif's
  firmware (ESP-Hosted), not ours, and talks to the ESP32-P4 over SDIO, a
  bus between the two chips. We don't update it.
- The **keyboard** (with its own small processor) and the **touch panel** are
  on I2C buses inside the Tab5.
- The **USB-C port** carries the serial console (typing and the log), a debug
  interface (JTAG), and is how new firmware is flashed.
- The **flash** (16 MB) holds the bootloader, two copies of the app (one runs,
  the other takes an update), and the settings (NVS). It is not encrypted.

## 2. What we protect (assets)

| Asset | Where it lives | What would hurt |
|---|---|---|
| The Tab5's SSH private key (Ed25519) | flash: `ssh/key`, or encrypted as `vault/ssh.key` with a passphrase; RAM only while logging in | someone logs in to your servers as you |
| The WireGuard private key | flash: `vpn/priv`, or encrypted as `vault/vpn.priv`; RAM while the tunnel is configured | someone joins your home network through the hub |
| The WireGuard preshared key, if there is one | flash: `vpn/psk`, or encrypted as `vault/vpn.psk`; RAM while the tunnel is configured | recorded tunnel traffic loses its margin against a future break of Curve25519 |
| The passphrase, and the data key it opens | never stored; the data key is in RAM while unlocked | the keys above can be read |
| Whom the Tab5 trusts: saved hosts, known server keys, pinned keys, `auto`, `voice`, `update from`, the hub's key and address | flash, in clear | the Tab5 talks to the wrong server, or fetches updates from it |
| The update trust: the public update key built into the firmware; the signing key on the builder's computer | firmware image; builder's computer | someone else's firmware is installed |
| Your sessions: what you type (passwords too), what the screen shows, the history | RAM | someone reads or changes them |
| The Tab5's integrity: it runs the firmware you installed, and its clock is about right | flash, the clock chip | everything above, later; a wrong clock locks the Tab5 out of the WireGuard hub |
| Wi-Fi passwords | flash, in clear | someone joins your Wi-Fi |
| The room's sound: the two microphones | RAM, a ring of half a second in `voice.c`, only while Ctrl+Space is held in a session to the `voice` host | someone listens to the room |

## 3. Who could attack, and from where

| | Attacker | Entry point | Can |
|---|---|---|---|
| A1 | A hostile or taken-over **SSH server** | the SSH connection, after you chose to connect | send any bytes to the terminal, any login questions, requests for channels; choose among the key exchanges we offer |
| A2 | Someone on the **network**: the same Wi-Fi, the LAN, or on the way across the internet | Wi-Fi, DNS, DHCP, NTP, any packet | read, change, drop or invent packets; answer in place of a server; send any time |
| A3 | A hostile **update server**, or whoever took it over | the SSH connection that fetches updates | everything A1 can; serve any files |
| A4 | Someone with the **Tab5 in their hands** for a moment | keyboard, touch, power button | (a) at the lock screen, (b) at the console with the keys locked, (c) unlocked |
| A5 | A **computer or charger on the USB cable**, or someone with the Tab5 and a cable for longer | USB-C port | type, read the screen and the log, use the debug interface, read and write the flash |
| A6 | The **ESP32-C6** and its firmware, if faulty or taken over | SDIO | everything A2 can, and send anything to the ESP-Hosted driver on the ESP32-P4 |
| A7 | The **supply chain**: a pull request, a component we use, GitHub Actions, the release | the repository, CI, the builder's computer | get code into the firmware that people build or flash |

**Out of scope**: attacks on your servers or on the hub themselves; measuring
power or radio emissions; glitching the chip; flaws in ESP-IDF, libssh,
libsodium, LVGL, the WireGuard library and ESP-Hosted (we update them and watch
for known flaws, but report them to their projects, as
[SECURITY.md](../SECURITY.md) says).

## 4. Trust boundaries

```text
   servers you log in to   update server   WireGuard hub   DNS, NTP, DHCP
            \                    |               |              /
             +------- Wi-Fi, LAN, internet: nothing here is trusted
                                 |
 ============================== B1 =========================================
  Tab5                           |
   +-----------------------------+---+          +---------------------------+
   | ESP32-C6: the Wi-Fi radio       |          | ESP32-P4: this firmware   |
   | Espressif's firmware, not ours  |== B2 ====|                           |
   +---------------------------------+   SDIO   |  ssh.c  term.c  vpn.c     |
                                                |  update.c  net.c          |
   keyboard and touch (I2C) ========== B4 =====>|  shell.c: owner() gates   |
                                                |  vault.c == B5 == the keys|
   USB-C: console, JTAG, flashing ==== B3 ======|  flash: settings, 2 apps  |
                                                +---------------------------+
 ============================================================================
   B6: your computer builds and signs updates; GitHub builds the releases
```

| | Boundary | What crosses it | What is checked there |
|---|---|---|---|
| B1 | Network ↔ Tab5 | SSH, WireGuard, NTP, DNS, DHCP, ping | Who a server is: its host key, before anything secret is sent. What a server sends: never trusted, also from a server whose key is right. The time: `clock_rule.c`. Updates: the two signatures. No TCP port is open (the Tab5 runs no server); WireGuard's UDP port takes only packets made for the Tab5's key |
| B2 | ESP32-C6 ↔ ESP32-P4 | every network packet, Wi-Fi events, the Wi-Fi passwords we hand it | Nothing beyond B1: the C6 is treated like the network. SSH and WireGuard are encrypted end to end from the ESP32-P4 |
| B3 | USB ↔ Tab5 | typed keys, the screen as text, the log, JTAG, flashing | Typing and the screen dump: `usb keys off`, and the lock screen. JTAG and flashing: **nothing** (see 5.5) |
| B4 | A person ↔ Tab5 | keys, touches | The lock screen takes every key. Settings that decide trust need the passphrase |
| B5 | Locked ↔ unlocked vault | the data key that opens the SSH and WireGuard keys | Argon2id, ChaCha20-Poly1305, a wait after wrong guesses |
| B6 | Build and release ↔ the Tab5 | firmware images | Network updates: two signatures, Ed25519 and ML-DSA-65, from the keys of whoever set up that Tab5. Releases: a signed tag, a signed build attestation, a reproducible build |

## 5. Threats, what stops them, and what remains

Each threat has a letter from STRIDE, a common way to sort them: **S**poofing
(pretending to be someone), **T**ampering (changing data), **R**epudiation,
**I**nformation disclosure, **D**enial of service, **E**levation of privilege
(getting control). Repudiation (denying what one did) hardly applies: the Tab5
keeps no records that someone would want to deny. "Stops it" names the file and
function; "Remains" is what is still possible.

### 5.1 A hostile SSH server (A1)

**Taking over the Tab5 with terminal output** (T, E). A server sends escape
sequences that make the terminal write out of bounds.
- Stops it: the terminal is libvterm with changes marked `HARDENED`
  (`components/libvterm/src/parser.c`: numbers in escape sequences stop growing,
  extra arguments replace the last one, a string cut off after ESC has no
  negative length; `state.c`: room for every code point, at most 16 combining
  characters, no endless loop for width 0, the saved cursor stays on a smaller
  screen; `screen.c`: sizes multiplied as `size_t`). `term.c` cuts history lines
  to `TERM_MAX_COLS` (`cb_pushline()`) and drops answers when its buffer is full
  (`cb_output()`). Tested: `test/run.sh fuzz` (AddressSanitizer and UBSan, with
  `char` unsigned as on the board) and the libFuzzer target `test/libfuzzer/term.c`,
  which found a signed overflow in the OSC number, fixed since (commit `bdee606`).
- Remains: libvterm is a large C library. Fuzzing finds many bugs, not all, and
  runs on a PC, not on the ESP32-P4.

**Fooling you with text** (S, T). Escape codes in a password question or an
error message clear the screen, draw a fake prompt, or write the clipboard.
- Stops it: text from a server outside a session (login questions, error
  messages) goes through `harmless()` in `ssh.c`, which turns control
  characters into `?` and cuts it at 199 characters. The terminal offers no
  clipboard (OSC 52 has no handler in `term.c`) and no window title. OSC 9 and
  777 ("needs you") are taken as a signal only: `cb_osc()` never looks at their
  text; so is the bell. A program that asked for mouse reports gets wheel turns
  from a touch drag or the scroll keys, nothing else, and only on the alternate screen, so a
  program that died with mouse reports on gets nothing typed at the prompt. Tested in `test/ssh.sh` ("hostile prompts": clear screen, OSC 52, C1
  controls as UTF-8 and as raw bytes; "a stranger's message is shown without
  its escape codes").
- Remains: **inside** a session the server draws the whole screen; that is what
  a terminal is for. It can draw something that looks like the Tab5's console or
  lock screen and ask for the passphrase. The status bar at the bottom is drawn
  by the Tab5, not by the server: while it shows `ssh ...`, what you type goes to
  the server.

**Making the Tab5 type for it** (T, E). Some terminals answer queries with text
the program chose, which then runs as a command.
- Stops it: libvterm answers only about its own state (device attributes,
  cursor position, modes, its version); `term.c` sets no clipboard or title
  callbacks. Keys typed on the Tab5 go to the session, nowhere else.

**Wearing it out** (D).
- Stops it: channels and requests nobody asked for (forwarded ports, X11, an
  agent) are refused at once by `refuse()` (`ssh_set_message_callback()` in
  `log_in_to()`); unrefused, libssh would keep each until the session ends.
  `test/ssh.sh` sends thousands and checks the memory. The login runs
  non-blocking with a time limit per step (`login_wait()`, `LOGIN_S`), at most
  12 steps, 3 wrong answers and 20 rounds of questions (`login()`,
  `ask_interactive()`): `test/ssh.sh` checks that 300 questions end the login in
  seconds. Only elliptic-curve key exchanges are offered (`KEY_EXCHANGES`), so a
  server can't pick an 8192-bit Diffie-Hellman that keeps the Tab5 busy.
  `pump()` reads at most four pieces before it looks at the keys again, and
  `term_write()` lets the drawing task in after each kilobyte, so Ctrl+C still
  works under a flood. The "needs you" mark changes at most once a second
  (`term_attention()`), also for a server that rings the bell nonstop. A silent server is asked after 30 s and dropped after
  10 more (`QUIET_S`, `ANSWER_S`).
- Remains: a server can end the session or keep the screen busy; that is its right.

**Running commands on the server you didn't mean** (T).
- Stops it: the folder given to `claude` may only have letters, digits and
  `~ / . _ -`, because it goes into a shell command on the server (`cmd_claude()`
  in `shell.c`). Host names are checked by `safe_name()`.

**Learning about you** (I).
- Remains: the Tab5 offers its public key to every server that accepts keys
  (`login()`), so servers can tell it is the same Tab5.

**Listening to the room** (I). Push-to-talk sends the microphones' sound to a
server.
- Stops it: only to the host named by `voice`, which takes the passphrase to set
  (`owner()` in `cmd_voice()`), and only in a session to it (`voice_host_is()`,
  which compares user, address and port with what `host add` saved). The
  microphone opens only while Ctrl+Space is held on the Tab5's own keyboard
  (`keymap_talk_held()`); the server can't open it, and neither can keys typed
  over USB, which have no releases. It closes when you let go, after 30 s
  (`TALK_MAX_MS` in `talk.c`), when the session ends, and at the lock
  (`engage_lock()` calls `voice_stop()`). While locked it can't open: the session
  goes on underneath, so `talk_held()` in `ssh.c` asks `keys_locked()` as well
  as the keys, and again right after the start (tested in `test/ssh.sh`). The
  reading task asks both too, for every 20 ms piece (`allowed()` in `voice.c`,
  tested in `test/voice_unit.c`), so a server that keeps `ssh.c` waiting can't
  hold the microphone open. `MIC` on red in the status bar shows
  it is open, and is never dropped from a full row. The sound goes on a second
  channel of the session that is already checked and encrypted; nothing new is
  trusted. The reading task wipes its own buffers after use; the last half
  second stays in the ring until the next press overwrites it.
- Stops it: what the server sends on that channel is read and thrown away,
  never shown; if it closes the channel, push-to-talk is off for the session
  (`voice_refuse()`). The Tab5 still accepts no channels of the server's
  (`refuse()`).
- Remains: whoever runs the voice host hears what you say while you hold the
  key, as intended. A hostile voice host learns nothing more than that.

### 5.2 Someone on the network (A2)

**Pretending to be your server** (S). A DNS answer, a rogue access point or a
router sends your SSH connection elsewhere.
- Stops it: `check_host()` in `ssh.c` checks the server's key **before** a
  password or key is offered (`log_in_to()` calls it before `login()`). The first
  time you are shown the fingerprint and asked; a key that changed is refused.
  With `host pin` only the pinned key is accepted, and only its type is offered
  to the server (`SSH_OPTIONS_HOSTKEYS` in `log_in_to()`), so it can't fall back
  to another key. No certificates, no RSA with SHA-1. Known keys and pins are
  kept under a short hash of host:port, with host:port in the value: an entry
  counts, and is replaced or removed, only for the host:port it names
  (`other_host()`), so a name made to have another server's hash gets nothing
  from that server's entry. Tested in `test/ssh.sh` (changed key, pinned key, a
  server that offers only another type, another server's entry in the place).
- Remains: the first connection to a server that isn't pinned. If someone is in
  the way at that moment and you answer yes, their key is saved. Compare the
  fingerprint with the server's (`ssh-keygen -l`), or pin it beforehand.

**Pretending to be the hub, or the update server** (S).
- Stops it: WireGuard accepts only the hub's public key (set with `vpn set`,
  checked by `valid_key()` in `vpn.c`). Updates must carry the right signatures
  (5.3), so who answers doesn't matter.

**Reading or changing traffic** (I, T).
- Stops it: SSH and WireGuard encrypt and authenticate everything. SSH's key
  exchange includes ML-KEM against future quantum computers (`KEY_EXCHANGES`).
  WireGuard's handshake has nothing like it of its own; a preshared key
  (`vpn psk`, `load()` in `vpn.c`) is mixed into it, so tunnel traffic recorded
  now can't be read later even if Curve25519 is broken.
- Remains: without a preshared key, someone who records the tunnel today and
  can break Curve25519 later can read it then. The preshared key protects only
  as well as it is kept, on the hub and in the vault on the Tab5. Network time
  (NTP), name lookups (DNS), ping, and which servers you connect to, when and
  how much, can be seen. Open Wi-Fi networks are allowed
  (`join()` in `net.c`); anyone who knows a WPA2 password can pretend to be
  that access point. That gives them A2's position, nothing more. A network
  remembered with a password is not joined open: `join()` asks for WPA2 at
  least, and the Wi-Fi screen asks before it joins one that now shows as open
  (`connect_to()` in `wifi_ui.c`, tested in `test/wifi_unit.c`).
  The ciphers and MACs are a fixed list (`CIPHERS`, `MACS`: ChaCha20-Poly1305,
  AES-GCM, AES-CTR, HMAC with SHA-2), so a newer libssh can't bring back CBC or
  SHA-1; a server that offers none of them is refused (`test/ssh.sh`).

**Pushing the clock** (T, D). NTP is not authenticated. A clock in the future
would make the hub refuse the Tab5's handshakes until its tunnel is reset.
- Stops it: `net.c` replaces ESP-IDF's `sntp_sync_time()`, so every answer
  passes `clock_judge()` in `clock_rule.c` before the clock is set: never before
  the running version was made (`clock_floor()`), at most 30 days after it when
  the clock had no time, and at most a day from where a known clock should be,
  also added up over restarts (`clock_moved()`, setting `clockmoved`; when that
  can't be saved, the clock chip keeps its time). Anything
  more needs your yes in `date`. lwIP's SNTP client takes only an answer from the
  server it asked that repeats the time of the question (`SNTP_CHECK_RESPONSE=2`
  in `main/CMakeLists.txt`; `net.c` stops the build if it is missing), so a
  stranger on the Wi-Fi has to see the question first. Tested: `test/run.sh`
  (`clock_rule.c`, and `net.c` in `test/net_unit.c`: which answers set the
  clock, what is saved and copied to the clock chip, your yes in `date`) and the
  libFuzzer target `test/libfuzzer/clock.c`, which simulates restarts.
- Remains: someone who sees the requests can move a known clock by up to a day,
  or a clock that lost its time to up to 30 days after the build, and the hub may
  then refuse the Tab5 for that long.

**Sending a new version back during its trial** (D).
- Stops it: until the server has shown its known key, anyone can break a
  connection. Only what the right server itself says counts against a new
  version (`trial_attempt()` in `main/trial_rule.h`); a lost connection or a
  failed key exchange is "unsure". Slowness doesn't count either: the trial
  ends a check that hangs only when no step of it got anywhere for a minute
  (`ssh_progress()`, `STILL_LIMIT_S`), and no single wait in `ssh.c` is longer
  than 30 s. Someone who holds back each answer for almost as long as the Tab5
  waits for it makes the check slow, not wrong. Tested in `test/update.sh`.

**Attacking the network code** (E).
- Stops it: there is little to reach. IPv6 is switched off
  (`sdkconfig.defaults`). The Tab5 runs no server and has no open TCP port. The
  one UDP port is WireGuard's, while a tunnel is set, and WireGuard drops
  packets not made for the Tab5's key. Wi-Fi names that aren't proper UTF-8,
  or hold control codes, are left out of the scan (`ssid_fits()` in `ssid.h`;
  tested in `test/net_unit.c` and the libFuzzer target `test/libfuzzer/ssid.c`,
  which checks it against Unicode's table of well-formed bytes), and the Wi-Fi
  screen shows the others as text, whatever else they hold (tested in
  `test/wifi_unit.c`).
- Remains: lwIP and the Wi-Fi driver are ESP-IDF's and Espressif's code.

**Making things slow or impossible** (D).
- Remains: anyone on the network can drop packets. That is not something a
  device can prevent.

### 5.3 A hostile update server (A3)

**Installing its own firmware** (T, E).
- Stops it: `manifest_read()` in `manifest.c` checks two signatures, Ed25519 and
  ML-DSA-65, with the keys built into the firmware **before** it reads any
  field. Both must be right, so whoever can break one of the two still can't
  install anything; a quantum computer is not known to break ML-DSA. No setting
  and no answer from the server switches the second one off: without the file
  that carries it, `manifest2`, nothing is installed. The format is
  fixed, line by line, and nothing may follow either signature. The image is hashed
  (SHA-256) as it is written, must have exactly the signed size and hash, and
  its own version must be the signed one (`take_image()`, `install()` in
  `update.c`). Only then is it made the one to start. A firmware built without
  the update keys installs nothing (`HAVE_KEY`), and one with only one of the two
  keys can't be built. Tested in `test/update.sh` (each signature from another
  key, left out or of another update, one bit changed, cut off, lines added or moved, control characters; and
  `update.c` itself: a download that is short, long, changed, too big, of
  another version or not newer is never made the one to start) and by the
  libFuzzer targets `test/libfuzzer/manifest.c` and `mldsa.c`.
- Remains: a version from before the second signature (0.2.0 among them) checks
  Ed25519 only. The Tab5 runs one again after `update back`, which warns
  (`before_checks_both()`), or when the first version with the check fails its
  trial, which the update server can cause.

**Installing an older version with known holes** (T).
- Stops it: only a strictly newer version is installed (`version_newer()`).
  `update back` needs the passphrase.

**Keeping the Tab5 where it is** (D).
- Remains: the update server can withhold updates, and during the trial of a new
  version it can send it back (refuse the signature, serve a wrong manifest, or only the old one). It
  can also make that check last for hours, sending the manifest a byte at a
  time: the version stays on trial until then, or until Ctrl+C. It can't make
  the Tab5 install anything.

**Hostile bytes** (E).
- Stops it: the manifest is at most 1024 bytes and its second signature 3,309
  (`take_manifest()`), its fields
  printable ASCII; the server's error output is not shown; 20 silent seconds end
  a download. All of 5.1 applies too.

**Stealing the signing key** (S, E). The signing key is the root of trust.
- Stops it: each person who builds makes their own key; there is no
  project-wide key. `tools/publish.py` keeps it encrypted with a passphrase,
  asks for it only after the build, and signs only a clean git tree.
- Remains: someone who controls the builder's computer can sign anything. A
  lost or leaked key means flashing over USB with a new one.

### 5.4 Someone with the Tab5 in their hands (A4)

**(a) At the lock screen** (`lock`, or 15 minutes without a key press).
- Stops it: every key goes to the lock screen's own queue (`push()` and
  `keys_lock()` in `keyboard.c`); typed-ahead keys are wiped; touch and the
  scroll keys do nothing (`touch_task()`, `push()`), as they could turn a
  program's mouse wheel; the terminal is not drawn (`screen_cover()` in `screen.c`);
  the data key is wiped (`vault_lock()`). Each wrong passphrase makes the next
  guess wait 2, 4, 8 ... 60 seconds, counted in flash **before** it is checked,
  so pulling the power gives no free guess (`vault_unlock()`,
  `vault_wait_seconds()`). Tested in `test/vault.sh`, and in `test/run.sh`:
  `test/keyboard_unit.c` (keys while locked, typed-ahead keys wiped from the
  queue's memory, a lock or unlock in the middle of a key's send), `test/touch_unit.c` (touch while locked) and
  `test/keyboard_unit.c` (keys and scroll keys while locked, typed-ahead keys
  wiped from the queue's memory), `test/touch_unit.c` (touch while locked) and
  `test/screen_unit.c` (whatever the terminal holds, the locked screen shows
  the same pixels), `test/seams_test.c` (the real keyboard, console, SSH client
  and terminal together: the lock wakes no waiting task as if a key had been
  pressed, nothing typed before it or on the lock screen gets through).
- Remains: an open SSH session goes on running, and a program in it can go on
  doing things. The WireGuard tunnel goes on, with its key in RAM. The terminal's
  history stays in RAM. The "needs you" mark is shown on the lock screen.

**(b) At the console with the keys locked** (the start-up question was
skipped with Ctrl+C).
- Stops it: whatever decides trust asks for the passphrase first: `owner()` in
  `shell.c` for `host add/rm`, `forget-host`, `auto`, `claude user@host`,
  `voice`, `lock after`, and `update from/back`; `unlock()` for `host pin/unpin`, `key`
  and `vpn`; `know_passphrase()` for `usb keys on`, `passphrase set` and
  `passphrase off`. A damaged lock counts as locked for good (`lock_damaged()`
  in `vault.c`). A new server's key can be accepted for one connection, but is
  not saved (`check_host()`). Tested in `test/ssh.sh`.
- Remains (known gaps):
  - Joining and forgetting Wi-Fi networks needs no passphrase.
  - Saying yes to a refused network time in `date`, and `tz`, need no
    passphrase. A wrong time can lock the Tab5 out of the hub.
  - `passphrase forget` deletes the keys without the passphrase. That is what
    forgetting it means, but it also lets a stranger destroy them. Afterwards
    there is no passphrase, so nothing asks for one. So that this can't be used
    to send a saved name quietly to another server, `forget` also deletes the
    saved hosts, their known and pinned keys, `auto`, the `claude` host and
    folder, `voice`, and the update host (`update from`): what is left plainly starts
    over, and the owner notices. Other settings stay (`usb keys`, `lock after`,
    Wi-Fi networks, the VPN settings, without which the tunnel would stop).
    The passphrase itself goes last, and only if all of that could be deleted:
    pulling the plug in the middle leaves it in place (`cmd_passphrase()`,
    tested in `test/shell_test.c`).
  - Logging in to a server with a password works, as it should.

**(c) Unlocked.**
- Out of scope: they can do what you can. Only changing or removing the
  passphrase asks for it again (`know_passphrase()`).

**(d) With time and a USB cable**, or a Tab5 that was taken and given back.
See 5.5.

### 5.5 A computer or charger on the USB cable (A5)

**Typing and reading the screen** (S, I). This is how `test/deck.py` works,
and it is on by default.
- Stops it: `usb keys off` makes `serial_task()` in `keyboard.c` throw away
  everything (and wipe it), and stops the screen dump (Ctrl+T). Keys from the
  cable that still wait in the queue go too (`keys_usb()`), so it can't have
  typed `usb keys on` behind it; a dump under way stops at the next row.
  Switching it on again has to be typed on the Tab5's keyboard, with the
  passphrase. While
  locked, typed keys go to the lock screen, and the dump is silent; one that is
  under way stops at the next row (`print_line()`). Tested in
  `test/run.sh` (`test/keyboard_unit.c`).
- Remains: with `usb keys on` (the default), a computer on the cable is someone
  at the keyboard: at an unlocked console it can log in to your servers.

**The log** (I).
- Remains: the log goes out over USB at any time, also while locked. Our log
  lines show Wi-Fi names, addresses, the hub's name and versions; none of them
  shows a key or a password.

**The debug port and flashing** (I, T, E).
- Remains, and **nothing stops it**: the same USB port carries JTAG
  ([debugging.md](debugging.md)). A computer on the cable can stop the processor
  and read or change its memory, also while locked and with `usb keys off`: the
  data key while unlocked, the WireGuard key, session contents. It can also
  restart the chip into its download mode, as `idf.py flash` does, read the
  whole flash and write other firmware. The flash is not encrypted and secure
  boot is off (both are set once in the chip and can't be undone). So:
  - Without a passphrase, the keys can be read from flash.
  - With one, the stored lock can be copied and guessed on a fast computer.
    Argon2id with 16 MB and three passes makes each guess expensive; a long
    passphrase is what really protects.
  - Settings (saved hosts, known and pinned keys, the update host) can be changed.
  - Changed firmware can wait for the passphrase.

  Plug the Tab5's USB port only into computers you trust; elsewhere use a
  charge-only cable or a USB data blocker. Flash a Tab5 that someone else had
  before you type your passphrase into it, and if one is lost, replace the keys
  it knew ([README](../README.md), "If you lose the Tab5").

### 5.6 The ESP32-C6 Wi-Fi chip (A6)

- It sees everything the network sees, and the Wi-Fi passwords, which it needs
  to join. It can send anything over SDIO to ESP-Hosted on the ESP32-P4.
- Stops it: nothing secret passes it unencrypted: SSH and WireGuard run on the
  ESP32-P4. All of 5.2 applies.
- Remains: its firmware is Espressif's factory firmware, which this project never
  updates (if an update fails there is no way back). `tools/check_deps.py hosted`
  (CI job `sbom`) keeps ESP-Hosted at the 3.1 version that fits it.
  `components/c6_sdio_fix` works around one of its faults. Flaws in it, or in
  ESP-Hosted's driver, are out of our reach.

### 5.7 The supply chain (A7)

**A malicious pull request** (T, E).
- Stops it: the maintainer reviews and merges every change. The one required
  check, `ok`, passes only when the unit tests, a 20-second run of
  `test/run.sh fuzz`, the update, vault and SSH tests, the firmware build (with
  `dependencies.lock` unchanged) and the site check pass; a change to nothing but
  docs and the site skips all but the site check. Other checks run on pull
  requests too but don't block a merge: CodeQL, the libFuzzer targets, the
  pre-commit hooks (cppcheck, gitleaks, actionlint, zizmor and more), coverage,
  `format`, and `dco`, which looks for every commit's sign-off; the maintainer
  doesn't merge without the sign-offs ([CONTRIBUTING.md](../CONTRIBUTING.md)).
  Workflows get at most read access by default and each job asks for more only
  where it needs it; they don't keep the checkout's token
  (`persist-credentials: false`), and actionlint and zizmor check them.
- Remains: there is one maintainer and no second reviewer
  ([governance.md](governance.md)).

**A component with a flaw or a backdoor** (T, E).
- Stops it: versions are pinned with hashes in `dependencies.lock`, and CI fails
  if a build changes it. GitHub Actions are pinned to commit hashes; Dependabot
  proposes updates to them and to the pre-commit hooks after a five-day wait.
  Weekly, and when the components change, CI makes an SBOM, checks it
  against known vulnerabilities (NVD) and the licence list. libvterm is a
  copy with every change marked and listed in its README, mldsa-native an
  unchanged one with its commit named.
- Remains: we trust Espressif's component registry and the upstream projects.

**A tampered release** (T).
- Stops it: releases are built by `release.yml` from a tag the maintainer signs, with a signed
  build attestation. The build is reproducible: CI job `same` builds twice in
  two folders and compares the bytes, and anyone can build a release again and
  compare it ([releasing.md](releasing.md)). CI holds no update signing key, so
  nothing CI makes can be installed over the network.
- Remains: someone who flashes a release over USB trusts it as much as they
  check it.

**A key in the repository** (I).
- Stops it: `main/update_key.h` and `*.pem` are ignored by git, a pre-commit hook
  refuses key files, gitleaks scans every commit and, in CI, the whole history.

## 6. Secure design principles

The principles of Saltzer and Schroeder (1975), and where the code follows them.

- **Economy of mechanism** (keep it small). The update manifest is six lines in
  a fixed order (`manifest.c`); two signing keys, no certificates, no TLS. SSH
  host certificates are not accepted, IPv6 is off. The rules that matter most
  (`clock_rule.c`, `manifest.c`, `trial_rule.h`, `statusbar.c`, `ssid.h`) are plain C with
  no ESP-IDF in them, tested on a PC.
- **Fail-safe defaults** (when in doubt, no). A server key that changed:
  refused. A damaged lock: locked for good, and no key is ever stored readable
  next to it (`locked_away()`, `lock_damaged()`). No update keys: no updates.
  A manifest with anything unexpected: refused. A network time outside the rule:
  not used. A new version that hasn't proved itself: the bootloader goes back
  (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`). During the unattended trial every
  question is answered no (`con_questions(false)`), so an unknown server key is
  not accepted.
- **Complete mediation** (check every time). Every secret is read through
  `secret_get()`, which looks at the lock each time. Every key goes through
  `push()`, which sends it to the lock screen while locked. Every command that
  changes saved hosts, server keys, the update host or the hub asks for the
  passphrase first (`owner()`, `unlock()`; section 8 lists what doesn't). Every
  network time goes through
  `sntp_sync_time()`; there is no other way to the clock. Every server text goes
  through `harmless()` or libvterm.
- **Open design**. All code is public. Security rests on keys and the
  passphrase, not on secret code; anyone can rebuild a release.
- **Separation of privilege** (more than one key). An update needs the signing
  key on the builder's computer **and** a place on the update server; neither is
  enough alone. A secret needs the passphrase to open the data key, and its own
  name to open (the name is sealed in, so the SSH key can't be swapped in for
  the WireGuard key, `store()`).
- **Least privilege**. The SSH client accepts no channels (`refuse()`) and asks
  for no forwarding. The update server's account can be limited to two commands
  ([updates.md](updates.md)). Only the hub's network goes through the tunnel,
  and our address must be in it (`same_net()` in `vpn.c`). CI workflows get only
  the permissions each job needs, and never a signing key.
- **Least common mechanism** (share little). The lock screen has its own key
  queue (`s_lock_queue`) and task (`lock_task`), apart from the console and the
  session.
- **Psychological acceptability** (security people will use). The first-use
  question shows the fingerprint; a refused key says what to do if it was
  expected. The Tab5 locks itself after 15 minutes, and a session survives the
  lock, so there is no reason to switch locking off. A short passphrase is
  allowed with a warning, and the advice is five random words.
- **Work factor and defence in depth**. Argon2id makes each offline guess cost
  memory and seconds, and guesses on the Tab5 wait. SNTP's own answer check and
  the clock rule both stand between the network and the clock. libvterm's fixes,
  the fuzzers, and the chip's stack guard and memory protection each catch what
  the others miss.

## 7. Common weaknesses, and how they are countered

The weaknesses come from the CWE list (Common Weakness Enumeration) that matter
for C firmware that talks to a network.

| Weakness | Where it is countered | How it is tested |
|---|---|---|
| Out-of-bounds write or read, buffer overflow (CWE-787, 125, 120) | sizes checked before copying: `manifest_read()`, `take_manifest()`, `take_image()`, `fetch()` in `vault.c`, `cb_pushline()`, `target_split()`; `snprintf`/`strlcpy` with the buffer's size; libvterm `HARDENED` | ASan and UBSan in `test/run.sh fuzz` (CI on every pull request, 10 minutes weekly) and in eleven libFuzzer targets (term, manifest, clock, statusbar, target, ssid, usbkeys, rtc, vault, vpn, sshhosts; 60 s per push, 10 minutes weekly); cppcheck; CodeQL |
| Stack overflow at run time (CWE-121) | stack canaries in every function with a buffer (`-fstack-protector-strong`, `CONFIG_COMPILER_STACK_CHECK_MODE_STRONG` in `sdkconfig.defaults`); on the board, ESP-IDF's defaults: the hardware stack guard (`CONFIG_ESP_SYSTEM_HW_STACK_GUARD`), FreeRTOS's stack canary check, memory protection with the CPU's PMP (`CONFIG_ESP_SYSTEM_MEMPROT`); stack sizes logged (`board_log_stacks()`) | the log after each SSH session |
| Integer overflow or wrap (CWE-190, 191) | libvterm: numbers in CSI and OSC stop growing, sizes as `size_t`, no negative string length; `distance()` and `limit()` in `clock_rule.c`; `__builtin_sub_overflow` in `gap_text()`; manifest size only digits, at most 16 MB; the stored Argon2 cost bounded (`read_lock()`) | UBSan in the fuzzers; the clock target across restarts; the OSC overflow was found this way |
| Endless loops, resource exhaustion (CWE-835, 400) | libvterm width-0 loop; 16 combining characters; `refuse()`; login limits; elliptic curves only; manifest and image sizes; the trial ends a check that stands still for a minute (`STILL_LIMIT_S`); full key queues drop keys | `test/ssh.sh`: channel flood, 300 prompts; fuzzers |
| Escape sequence injection into the terminal (CWE-150) | `harmless()`; no clipboard or title; OSC 9/777 text never read; Wi-Fi names with control characters left out (`test/run.sh`); the manifest's note printable ASCII only | `test/ssh.sh` hostile prompts; `test/update.sh` control characters; fuzzers |
| Command injection on the server (CWE-78) | `claude`'s folder from a short list of characters; `safe_name()`; update commands are fixed strings (`WAYS` in `update.c`) | review |
| Wrong host verification (CWE-295, 322) | `check_host()` before any credential; pins limit the offered key type; a known key or pin counts only for the host:port saved with it | `test/ssh.sh` |
| Signature checked badly (CWE-347) | verify first, read after; both of two signatures; fixed format; nothing after the signature; hash compared in constant time (`sodium_memcmp()`) | `test/update.sh`; manifest fuzzer |
| Home-made or weak cryptography (CWE-327, 326) | none of our own: libsodium (Argon2id, ChaCha20-Poly1305, Ed25519, SHA-256), libssh on Mbed TLS (ML-KEM with Curve25519, Curve25519, P-384), the WireGuard library, mldsa-native (ML-DSA-65). Updates and SSH's key exchange don't rest on elliptic curves alone; the tunnel's key agreement, SSH logins and host keys still do | `test/vault.sh`, `test/update.sh`, `test/mldsa.sh`, `test/ssh.sh` against OpenSSH |
| Weak random numbers, nonce reuse (CWE-330, 323) | the hardware random number generator is libsodium's source (`app_main()` sets it before `sodium_init()`); on the ESP32-P4, which has no radio, ESP-IDF keeps its noise source on. Each sealing takes a new random 12-byte nonce (`seal()`); a data key seals only a handful of secrets in its life, and each lock has a new salt, so a fresh key | `test/vault.sh` |
| Weak password hashing (CWE-916) | Argon2id, 16 MB, three passes, about 3 s on the Tab5; a weaker lock from an older version is made new at unlock | `test/vault.sh` |
| Unlimited guessing (CWE-307) | 2 ... 60 s wait, counted before the check, kept in flash; if it can't be saved, 60 s for each guess and after each start (`vault_wait_seconds()`) | `test/vault.sh` ("a restart doesn't start over", "counted before it is checked", "flash full") |
| Keys in the source or in clear (CWE-798, 312, 256) | no key in the repository (git ignore, hook, gitleaks); SSH passwords never stored or logged; the keys encrypted with a passphrase. **Not** countered: Wi-Fi passwords and settings are stored in clear | gitleaks in pre-commit and CI |
| Secrets left in memory (CWE-226, 244) | `wipe()` loops the compiler can't drop, `sodium_memzero()`; an SSH password also when the login is given up with Ctrl+C; the passphrase and the WireGuard preshared key in the console's buffers, the key queues (`keys_scrub()`) and the USB buffer are overwritten, and a preshared key typed after `vpn psk` is wiped from the line, dropped from the history and cleared from the screen; `vpn.c` wipes its copies of the WireGuard keys each time before it reads them again, and when the tunnel can't start; libssh burns a freed Ed25519 key; the data key is wiped at `lock`. **Not** countered: the WireGuard keys stay in RAM while the tunnel is configured, and the WireGuard library (`esp_wireguard.c`, downloaded, not ours) keeps the last preshared key it decoded in a static buffer of its own, also after `vpn psk off`, until the next one or a restart; text cleared from the screen's history (`clear`) stays in RAM until new lines take its place; the USB driver's own buffer | `test/run.sh` (the key queues' slots and the USB buffer: `test/keyboard_unit.c`; no copy of a preshared key in the console's memory: `test/shell_test.c`); `test/update.sh` (`vpn.c`'s copies wiped: `test/vpn_unit.c`); `test/ssh.sh` (a half-typed password after Ctrl+C); review |
| Time of check to time of use (CWE-367) | the image is fetched in a second connection, but bound by the signed hash and checked before it is made bootable; a guess is counted before it is checked; `engage_lock()` sets the lock in one atomic step; a key chooses its queue and goes in under the same mutex the lock takes to switch and wipe (`push()`, `keys_lock()`); secrets are read and written under one mutex; `passphrase set` writes in an order a power cut can't break, and one write decides `passphrase off`, which the next start finishes (`settle()`); a socket that libssh already closed is not closed again (`log_in_to()`, `hang_up()`) | `test/vault.sh`; review |
| Unchecked input (CWE-20) | `vpn_set()` and `vpn_set_psk()` check everything before they save anything; `ssh_pin_host()` checks the fingerprint's form; `target_split()` refuses names that are too long instead of cutting them | `test/run.sh`, `test/update.sh` (`vpn_set()`, `vpn_set_psk()`), target, vpn and sshhosts fuzzers, `test/ssh.sh` |
| Code downloaded without a check (CWE-494) | signed updates; release attestation and reproducible builds | `test/update.sh`; CI job `same` |
| Secrets in the log (CWE-532) | none of our log lines shows a key or a password | review of every `ESP_LOG` call |

`tools/coverage.sh` (CI job `coverage`) shows which lines of `main/` the PC tests
reach.

## 8. Known gaps

What this document found missing, in one place. None of them is a secret.

1. **The flash is not encrypted and secure boot is off.** With a USB cable the
   flash can be read and other firmware installed (5.5).
2. **The USB port's debug interface and download mode are always on.** `usb keys
   off` doesn't change that. Typing over USB is on by default.
3. **Settings are stored in clear and can be changed by whoever has the flash**:
   Wi-Fi passwords, saved hosts, known and pinned server keys, the update host.
4. **Under the lock**, sessions go on, the WireGuard keys stay in RAM, the
   tunnel stays up, and the terminal's history stays in RAM.
5. **Not behind the passphrase**: Wi-Fi networks, accepting a new server's key
   on first use, taking a refused network time in `date`, the time zone,
   `passphrase forget`, which deletes the keys, the saved hosts with their
   known and pinned keys, and where `auto`, `claude` and updates connect
   to (5.4 b).
6. **The clock** can be moved by up to a day (30 days after it lost its time) by
   someone who sees the NTP requests (5.2).
7. **The ESP32-C6's firmware** is never updated (5.6).
8. **The update server** can withhold updates and send a new version back
   during its trial (5.3).
9. **One maintainer**, no second reviewer (5.7).
10. **The SSH tests** (`test/ssh.sh`) run `ssh.c` with the PC's libssh, not the
    copy the firmware builds. The other tests use the same sources as the
    firmware (libvterm, libsodium, `main/`), but run them on a PC.

## 9. Keeping this document current

- A pull request that changes what crosses a boundary in section 4 updates this
  document in the same pull request. That includes: a new kind of data from a
  server or the network, a new port or protocol, a new setting or command that
  decides whom the Tab5 trusts (it must call `owner()`), changes to the vault,
  updates, the clock rule, USB input or the lock screen, a new component, and
  new permissions for a workflow. The pull request checklist asks for it
  ([CONTRIBUTING.md](../CONTRIBUTING.md), "Pull requests").
- A fixed vulnerability adds its lesson here.
- Last full review: 2026-12-19, against commit `451614f`.
