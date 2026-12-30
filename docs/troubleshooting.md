# Troubleshooting

Look for the message the Tab5 printed (the quotes below are what the firmware says) or for the
step that failed. For anything not here, `idf.py monitor` shows the Tab5's log, which often says more;
please open an issue with the lines around the problem. [debugging.md](debugging.md) explains the log, crashes,
and how to use a debugger.

Contents: [Flashing and building](#flashing-and-building) ·
[Keyboard and screen](#keyboard-and-screen) · [Wi-Fi](#wi-fi) · [SSH](#ssh) · [VPN](#vpn) ·
[Clock](#clock) · [Passphrase](#passphrase) · [Updates](#updates) · [Settings memory full](#settings-memory-full) ·
[Starting over](#starting-over)

## Flashing and building

| What you see | What it means, what to do |
|---|---|
| `idf.py: command not found` | ESP-IDF isn't activated in this terminal. Run the activation script ([getting-started.md](getting-started.md#check-it)). |
| `idf.py --version` says something other than `v6.1.1` | Another ESP-IDF is active. Activate v6.1.1 and run `idf.py fullclean`, because a `build/` folder made by another version doesn't mix. |
| The build can't download components | It needs the internet the first time (the component registry). Run `idf.py build` again; behind a proxy, set the usual `https_proxy`. |
| The build breaks after you changed ESP-IDF or moved the folder | `idf.py fullclean`, then build again. |
| No serial port shows up | Almost always the cable: use one that carries data. Then another USB port. On Windows, `eim install-drivers`. |
| `could not open port /dev/ttyACM0 ... Permission denied` | Linux: `sudo usermod -aG dialout $USER`, then log out and in (`uucp` on Arch). |
| `Could not open /dev/ttyACM0, the port is busy or doesn't exist` | Another program holds it: a running `idf.py monitor`, a serial terminal, or on Linux possibly ModemManager. Close them (`sudo systemctl stop ModemManager` if you have it). |
| `Failed to connect to ESP32-P4: No serial data received`, or flashing stalls at "Connecting..." | Put the Tab5 into download mode by hand: connect USB, **hold the power button until the green LED blinks, release it**, flash again ([M5Stack's description](https://docs.m5stack.com/en/core/Tab5)). If it is stuck on, double-click the power button to switch it off first. |
| The Tab5 doesn't start after flashing (black screen, restarts again and again) | Watch `idf.py monitor`. Flash again; if it still fails, [erase and flash again](#starting-over), and open an issue with the log. |
| After flashing the Tab5's port disappeared | Normal while it restarts. It comes back in a few seconds. |
| A build "without a signing key" | Not an error: see [getting-started.md](getting-started.md#7-the-update-key-recommended). |

The Wi-Fi chip's firmware (an ESP32-C6 on the Tab5's board) is not part of this project. **Never flash it**:
if that goes wrong there is no way back.

## Keyboard and screen

| What you see | What to do |
|---|---|
| `info` says `keyboard not attached` | Attach the Tab5 Keyboard firmly. It can be attached while running; the log says `Tab5 Keyboard attached`. Meanwhile you can type in `idf.py monitor`. |
| Nothing happens when you type, the cursor doesn't move | An SSH session or a question may be waiting. Try Ctrl+C, or Ctrl+Alt+Del to drop a connection. If the screen shows `Locked` and `Passphrase:`, type the passphrase ([Passphrase](#passphrase)). |
| Typing in `idf.py monitor` (or `test/deck.py`) does nothing, and Ctrl+T prints no screen | `usb keys off` was typed on the Tab5. Type `usb keys on` on the Tab5's own keyboard (it asks for the passphrase, if there is one). |
| The picture is upside down | `flip`. |
| The text is too small or too large | Ctrl+Alt with `+` or `-`, or `font +`, `font -`. |
| Too dark | Ctrl+Alt with up and down. |
| `All settings were lost: the settings memory could not be read and was erased.` | The flash area for settings was damaged and has been erased. Wi-Fi, saved servers, the passphrase and the Tab5's keys are gone. Join Wi-Fi again (`wifi`); give your servers the new key `key` shows and the hub the one `vpn` shows. The Tab5 asks about each server's key as at a first connection. |

## Wi-Fi

| What you see | What it means |
|---|---|
| `Waiting for Wi-Fi...` then `No Wi-Fi. Type wifi to choose a network.` | The Tab5 waited 20 seconds. Type `wifi`, choose a network. |
| `Could not connect to <name>: not found (too far away, or 5 GHz only?)` | The Tab5's radio is 2.4 GHz only. Is your router's 2.4 GHz network switched on? |
| `... wrong password?` | Try again. Passwords are case sensitive. |
| `... its security type isn't supported (WPA2 or WPA3 with a password, or open)` | Not supported: older WEP, or enterprise (802.1X) networks. |
| `... no answer` | Try `R` for a new scan, or move closer. |
| `Connected to <name>. Could not save that: ...` | It works until the next start, but is not remembered: [Settings memory full](#settings-memory-full). |
| `The Wi-Fi chip did not start (see the serial log).` | `restart`; if it stays, switch the Tab5 off and on again. If it still stays, open an issue with the log. Don't touch the chip's firmware. |

## SSH

| What you see | What it means, what to do |
|---|---|
| `That doesn't look like user@host or user@host:port` | Not understood: the host name may only have letters, digits and `. _ -`; after a `:` comes the port, 1 to 65535. The same message appears when the user name is left empty. |
| `The user name can have 32 characters at most.` / `The host name can have 64 characters at most.` | Longer names are refused instead of being cut short, which would connect to another computer. |
| `First save it, with its user name: host add NAME user@address` | `auto NAME` needs a saved host with a user name. |
| `<host>: name not found` | The name can't be resolved. Is the Tab5 on a network that knows it? `pc.local` names (mDNS) often only work on the same network; use the address, or a saved host. `ping <host>` tests it. |
| `<host> port 22: no answer (is it on, and does its firewall allow SSH?)` | Server off, wrong address, or a firewall. After 10 seconds. |
| `<host> port 22: connection refused (no SSH server there?)` | The computer is there, but no SSH server runs on that port. |
| `Waiting for the VPN...` then `The VPN doesn't answer. See: vpn` | The host is behind the tunnel and the tunnel isn't up: [VPN](#vpn). |
| `First connection to <host>. Its ssh-ed25519 key is ...` | Not an error: [using.md](using.md#3-ssh-your-first-connection). |
| `THE SERVER'S KEY HAS CHANGED - not connecting.` | The saved key and the server's key differ: either the server was reinstalled (or its host keys regenerated), or **something is pretending to be it**. If you know why, `forget-host <host>` (with `:port` if not 22) and connect again; if you don't, don't. |
| `NOT THE PINNED KEY - not connecting.` | The server shows another key than the one pinned with `host pin`. `forget-host` doesn't help here: only if you know the server got a new key, `host unpin <name>` and pin the new one ([using.md](using.md#pin-a-servers-key)). |
| `Not changed: the pin of <host:port> is saved in the same place.` | `host pin` or `host unpin` for a server whose place (a short hash of its name and port) holds the pin of another server. That pin stays, and this server can't be pinned. Very unlikely by chance: a name may have been made to look like the other one's. |
| `Not changed: the known key of <host:port> is saved in the same place.` | `forget-host` for a server whose place holds the saved key of another server. That key stays, and this server's key is asked about at each connection. Very unlikely by chance, as above. |
| `Not saved, because the keys are locked (see: passphrase). You will be asked again.` | You said yes to a new server's key without having given the passphrase: it counts for this connection only. `passphrase` unlocks, then connect again. |
| `Could not save that: ...` and `So you will be asked again.` | The server's key could not be saved: [Settings memory full](#settings-memory-full). |
| `<user>@<host>'s password:` again and `Permission denied.` | Wrong password. After three tries it gives up with `Not logged in.` |
| `This server only accepts keys. Type key to see this Tab5's key.` | Put the Tab5's key into `~/.ssh/authorized_keys` there ([using.md](using.md#log-in-with-a-key-no-password)). |
| `This Tab5's key is locked, see: passphrase` | You pressed Ctrl+C at the passphrase question. `passphrase` asks again. |
| `The server takes this Tab5's key, but not its signature.` | The server knows the key but refuses what the Tab5 sends. Newer servers may refuse some algorithms: open an issue with the server's version. After `key new`, the server has to know the new key. |
| `The server doesn't go on with the login.` | No progress for 30 seconds. |
| `Connection lost: ...` | The network or the server went away. With `auto`, it reconnects. |
| `Connection to <host> closed.` | The session ended: `exit`, or a command that ended on the server. With ", the session was stopped there", something there killed it. With `auto`, only an ending with an error status counts as a drop and is tried again. |
| `Disconnected.` | You pressed Ctrl+Alt+Del. |
| `Stopped.` | You pressed Ctrl+C while the Tab5 was logging in. |
| `Claude Code is not installed here.` | `claude` found no `claude` command on that computer. |

If the Tab5 prints an error from the SSH library right after `Connecting to ...` (before any key question), the server and the
Tab5 may have no algorithm in common. The Tab5 offers Ed25519 keys and modern key exchange; check the server's `sshd_config`
for an Ed25519 host key, and open an issue with the server's SSH version.

## VPN

| What you see | What to do |
|---|---|
| `That isn't right. Example: vpn set ...` | Four arguments are needed: the Tab5's address, the hub's public key, `host:port`, and the network. The network must contain the Tab5's own address (for example `192.0.2.20` inside `192.0.2.0/24`). |
| `Tunnel to ...: no answer` | Wi-Fi is up? Is the clock set (the tunnel waits for it)? On the hub: is this Tab5's public key added as a peer, with the same address you gave `vpn set`? Is the UDP port open on the hub's side? |
| `No tunnel yet: vpn set ...` | Not set up: [using.md](using.md#4-wireguard). |
| The tunnel was fine and now the hub ignores the Tab5 | A wrong clock can do that: the hub refuses handshakes older than one it has seen. See [Clock](#clock). |

## Clock

| What you see | What it means |
|---|---|
| `--:--` in the status bar | The clock is before 2026: neither the clock chip nor the network has given a time yet (no Wi-Fi, or no internet). |
| `UTC` next to the time | You haven't set a zone: `tz` with your zone (see `tz`). |
| `The network's time is ... later/earlier than this Tab5's clock, so it was not used.` | The Tab5 doesn't move its clock more than one day, and on the first start not further than 30 days after the build. Look at `date`: if the network is right, say yes there. |
| `The network's time, ..., is earlier than this version of the app, so it was not used.` | The time on offer is before the firmware was built. Something is wrong with it. |

## Passphrase

| What you see | What to do |
|---|---|
| `Passphrase:` at start | You set one. Ctrl+C skips it (`locked` in the status bar). |
| `That is not it.` | Wrong passphrase; asks again. |
| `Wrong guesses make the next one wait: 8 s...` | After wrong guesses the next try has to wait 2, 4, 8 ... up to 60 seconds, also after a restart. Wait, then type it carefully (Caps Lock?). The right one resets it. If it is 60 seconds after every start, the count can't be saved: [Settings memory full](#settings-memory-full). |
| The screen says only `Locked` and `Passphrase:` | `lock`, or 15 minutes (`lock after`) without a key press, locked the Tab5. Type the passphrase and Enter; a session that was open is still there. If you set no passphrase this can't happen. |
| `There is no passphrase, so there is nothing to lock with.` | `lock` needs a passphrase: `passphrase set`. |
| `usage: lock after MINUTES   (1 to 999) or   lock after off` | The pause has to be a whole number of minutes from 1 to 999, or `off`. |
| `What is stored about the passphrase is damaged ...` | The saved lock can't be read (the settings memory is damaged, or another version of the app wrote it in a form this one doesn't know). The keys can't be opened, and the Tab5 won't store new ones unprotected. `passphrase forget` deletes the keys and starts over; if you just went back to an older version with `update back`, try the newer one again first. |
| `Nothing has changed.` after Ctrl+C at `Passphrase:` | `host add`, `host rm`, `forget-host`, `auto NAME`, `auto off`, `claude user@host`, `lock after`, `update from` and `update back` need the passphrase first (with one set). So do `passphrase set`, `passphrase off` and `usb keys on`, which ask for the one you have now. |
| `The keys stay locked. passphrase asks again.` after Ctrl+C at `Passphrase:` | The same for `host pin`, `host unpin`, `key`, `key new` and `vpn`. |
| `It needs 8 characters at least.` | Choose a longer one. |
| `That is short. ...` | A passphrase of less than 12 characters is accepted, but can be guessed on a fast computer. `passphrase set` again with a longer one. |
| You forgot it | `passphrase forget` deletes the passphrase **and** the Tab5's SSH and WireGuard keys, the saved hosts with their known and pinned keys, and `auto`. New keys are made on demand (`key`, `vpn`); tell your servers and the hub, and add the hosts again. |

## Updates

The messages of `update` and of the trial of a new version are explained in [updates.md](updates.md). The two you will meet first:

| What you see | What it means |
|---|---|
| `Updates are off: it was built without signing keys (see docs/updates.md).` | This build has no `main/update_key.h` and `main/update_key_pq.h`: [getting-started.md](getting-started.md#7-the-update-key-recommended). |
| `Where do updates come from? update from NAME (a saved host)` | Neither `update from` nor `auto` names a host. Save the server (`host add`), then `update from NAME`. Without it, `update` uses the host `auto` connects to. |
| `The one on offer is older (...). Nothing to do.` | The server has an older version than the one that runs. |
| `This version was tried before, and did not stay.` | It was installed once and then went back (or was sent back). It still asks whether to install it. |
| `Waiting for the network, to try out this new version. Any key: later.` | A new version on trial waits up to a minute and a half for Wi-Fi and the tunnel. A key skips that, and the check runs before the next prompt. |
| `Trying again in N s.` | The trial's check of the update server failed in a way that doesn't count against the version, so it tries again: up to three tries, after 10 and 20 seconds. |
| `No update information from <host>.` | The server was reached, but `~/cyberdeck/manifest2` isn't there (publish with the current `tools/publish.py`), or the key may only run certain commands and `cyberdeck-update manifest2` [is not one of them](updates.md#if-the-tab5s-key-may-only-run-one-command). |
| `The update is not signed with the right keys. Not installing it.` | One of its two signatures, or both, is from another key than the ones in this build. The log over USB says which. |

## Settings memory full

The settings have 24 KB of flash (`nvs` in [partitions.csv](../partitions.csv)): 630 entries of 32 bytes.
`info` shows how many are in use, `settings  412 of 630 entries used`, and adds `nearly full` from 90 %
on. Each server whose key you trusted takes about four entries, so after Wi-Fi, hosts, keys and the rest
there is room for about a hundred.

Every command that saves something says so when it could not, and why:

| Message | What it means |
|---|---|
| `Could not save that: the settings memory is full (see troubleshooting).` | There is no room: make some, as below. `idf.py monitor` shows `Saving ...: ESP_ERR_NVS_NOT_ENOUGH_SPACE`. |
| `Could not save that: the settings memory failed (see the serial log).` | The flash refused it. `idf.py monitor` shows `Saving GROUP/NAME:` and why. If it stays, the memory may be damaged: see [Starting over](#starting-over). |
| `Could not save that: it is too long.` | A mistake in the app: please open an issue. |

A font, a time zone, `usb keys off` or a Wi-Fi network that could not be saved still holds until the next
start; after a restart it is as it was before.

Make room by removing what you no longer use: `forget-host HOST` for old servers, `host rm NAME`,
`host unpin NAME`, and `F` on old networks in `wifi`.

## Starting over

From the lightest to the heaviest. Each loses what it says and nothing more.

1. **One thing.** `host rm NAME`, `auto off`, `forget-host HOST`, `wifi` then `F` on a network, `key new`,
   `vpn set ...`, `passphrase off` or `forget`, `update back` (the version before the current one).
2. **All settings** (Wi-Fi networks, saved hosts, the Tab5's SSH and WireGuard keys, the passphrase, the time zone,
   the update server). The firmware stays. With the Tab5 connected and in a terminal where ESP-IDF is active:

   ```bash
   esptool --chip esp32p4 -p PORT erase-region 0x9000 0x6000
   ```

   (`0x9000` and `0x6000` are the settings area, `nvs` in [partitions.csv](../partitions.csv).) Restart the Tab5,
   and set it up again as in [using.md](using.md); servers and the hub need the new keys.
3. **Everything.** `idf.py -p PORT erase-flash` wipes the **whole** flash: the settings, the firmware,
   and the M5Stack demo with its data. The Tab5 does nothing until you flash again
   (`idf.py -p PORT flash`, [getting-started.md](getting-started.md#8-flash)). The Wi-Fi chip is a separate chip, and isn't touched. To get M5Stack's software back, write your backup
   ([getting-started.md](getting-started.md#6-back-up-what-is-on-the-tab5)) or use M5Stack's factory images.
