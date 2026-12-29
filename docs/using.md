# Using the Tab5

You have flashed the firmware ([getting-started.md](getting-started.md)) and attached the Tab5
Keyboard. This page goes from the first prompt to a saved server that connects by itself.
Examples use made-up names: `pc.local` is your computer, `me` your user name on it,
and addresses in `192.0.2.0/24` (a range reserved for examples) stand for your own.

## The prompt and the keyboard

At the prompt `tab5 >` you type a command and press Enter. `help` lists all commands and `keys` the
special keys. Editing works as in most shells:

| Key | What it does |
|---|---|
| Left, Right, Home, End | move in the line (Home and End are `Sym` + Left and Right) |
| Up, Down | the last 20 lines you typed |
| Del | delete the character after the cursor |
| Tab | complete a command, or after it a saved host's name |
| Ctrl+A, Ctrl+E | start, end of the line |
| Ctrl+U, Ctrl+K, Ctrl+W | delete to the start, to the end, one word |
| Ctrl+L | clear the screen |
| Ctrl+C | give up what you are typing, or a question the Tab5 asks |
| Ctrl+D | on an empty line, the same as Ctrl+C |

The keyboard has 70 keys and fewer than a PC's, so some are combinations. `Aa` is Shift and `Sym`
reaches the symbol at the top right of a key, and more:

| Keys | |
|---|---|
| Aa | hold: Shift; tap: one capital; double tap: caps lock (tap again to end) |
| Sym | the symbol at the top right of a key |
| Sym + 1 … 0, -, + | F1 … F12 |
| Sym + arrows | Up: Page Up, Down: Page Down, Left: Home, Right: End |
| Sym + Backspace | Insert |
| Sym + Aa + up/down | scroll back through earlier text (the status bar shows how far); in tmux, see below |
| Ctrl + Alt + `+` / `-` | text size (the same as `font +` and `font -`): three sizes, up to 128 × 35 characters |
| Ctrl + Alt + up/down | brightness |
| Ctrl + Alt + Del | drop the SSH connection, if it hangs; it also stops an `update` download |
| Alt + Enter | new line without sending (Claude Code) |

`Esc` and `Tab` have their own keys. `flip` turns the picture upside down, for when the
keyboard sits on the other side.

**Touch** scrolls too: drag a finger down over the text to see earlier lines, up to come back; the text
follows the finger line by line. A tap while you are scrolled back returns to the live screen. Touch only
scrolls: it never types anything, a touch on the status bar or with two fingers does nothing, and it does
nothing while the Tab5 is locked. It doesn't count as using the Tab5 either: only key presses keep it from
locking itself, so a touch in a bag can't keep it unlocked.

Full-screen programs (vim, htop, tmux) have no history of the Tab5's to scroll. If one of them reads the
mouse, though, touch and Sym + Aa + up/down turn its mouse wheel instead: one turn for each line the finger
moves (five per key press), at the place the finger first touched, so that tmux scrolls the pane under it.
The program decides how far a turn goes; tmux moves five lines. tmux reads the mouse only with this line in
`~/.tmux.conf` on the computer you connect to:

```text
set -g mouse on
```

Then a drag down over Claude Code in tmux scrolls back through what it wrote, in tmux's copy mode;
scrolling down to the end, or `q`, leaves it. Without the mouse on, scrolling in a full-screen program does
nothing, and nothing is sent.
locking itself, so a touch in a bag can't keep it unlocked. Keys typed over the USB cable count (`usb keys off` stops those), and so does a key held down that repeats. Full-screen programs (vim, htop, tmux) have no

## The status bar

The bottom row of the screen. **Left:** where you are: `tab5`, or `ssh user@name` inside a session.
**Middle:** the modifier keys that are on (`CAPS` while caps lock is on, Shift, Ctrl, Alt, Sym; when the row is
full, ⇪ ⇧ ⌃ ⌥ stand for the first four), or how far you have scrolled back.
**Right,** from the inside out:

- ` ✻ ` on orange: a program in the session asks for you, for instance Claude Code when it has finished or waits
  for an answer (see [Claude Code](#6-claude-code)). It goes at your next key press in the session, or when the
  session ends. The keyboard's right light is orange as long as it is there.
- `MIC` on red: the microphone is open, while you hold Ctrl+Space in a session to the voice host (see
  [Talk instead of typing](#talk-instead-of-typing)). `MIC refused` or `MIC failed` for 3 seconds: it didn't work.
- `locked`: the keys wait for your [passphrase](#5-the-passphrase) (also while the lock screen is up).
- `trial`: a new version has not yet proved itself; see [updates.md](updates.md#what-keeps-it-safe).
- `VPN`: green when the WireGuard tunnel is up, red when it doesn't answer, grey otherwise.
- the Wi-Fi name and signal bars,
- the battery (`+` while charging, red below 15%; the percent is an estimate from the voltage and the current, and shows 100% when the charger is done). When it reaches 10% without a charger, `battery low` on red
  stands next to it for a minute, once; it comes again only after the battery was charged above 10%.
  A charger ends it at once,
- the time and its zone: `--:--` until the network has told the time, and `UTC` until you set a zone with `tz`.
- the time and its zone: `--:--` while the clock is before 2026, that is, neither the clock chip nor the network has given a time, and `UTC` until you set a zone with `tz`.

When the row is full, this gives way, one step at a time: names are shortened with `…`, the modifier keys
turn into symbols, the Wi-Fi name goes (the bars stay), then the zone (and `MIC refused` becomes `MIC!`), then
`locked` and `trial`, and last the middle. ` ✻ `, `MIC`, `VPN`, the battery and the time always stay (on a very
narrow screen with `MIC`, the bars and `VPN` go too).

## 1. Wi-Fi

```text
tab5 > wifi
```

This opens a settings screen. Up and Down choose a network, **Enter** connects (it asks for the password
if it doesn't have one), **F** forgets a saved network, **H** joins a hidden one, **R** scans again,
**Esc** or **Q** leaves. The Tab5 remembers 8 networks and joins the strongest one it knows after a restart.

You should see `Connected to <name>. It will be used again whenever it is in range.` and the name and
signal bars in the status bar. If it fails the screen says why: "not found (too far away, or 5 GHz only?)",
"wrong password?", or "its security type isn't supported (WPA2 or WPA3 with a password, or open)".
The Tab5 has a 2.4 GHz radio only: a network that is 5 GHz only never shows up.

If a remembered network that had a password now shows as open, the screen says so and asks before it connects
without one: anyone nearby can put up an open network with the same name. Say no unless you know it was changed.

`info` shows the state of everything: the Wi-Fi name, address and signal, battery, version. The power row gives volts, amps and watts
the way a USB power meter does (`0.52 A in`: into the battery, `out`: out of it), so you can compare the two.

## 2. The clock

```text
tab5 > tz EST5EDT,M3.2.0,M11.1.0
```

The zone is a *POSIX TZ string*: `tz` without an argument shows three examples (US Eastern, US Pacific,
Central Europe), and you will find yours in lists of "POSIX time zone strings". It is saved. After it,
`tz` prints the date and time; `date` prints them too.

The Tab5 takes the time from the internet (pool.ntp.org) and keeps it in its clock chip, which has a
battery of its own. Nobody vouches for that time, and a hostile Wi-Fi could send a wrong one; a time in the future would make
a WireGuard hub refuse the Tab5 later. So the Tab5 never takes a time from before its app's version (the
time of the source's last change, shown by `info`), and
it moves a clock that already has the time by one day at most, also over many restarts. A clock that has no time yet
(the first start) takes one up to 30 days after that. If the network's time is further off, the
console says once `The network's time is ... than this Tab5's clock, so it was not used.`, and `date`
shows both times and asks `Set the clock to the network's time? (yes/no)`.

## 3. SSH: your first connection

SSH logs you in to another computer; you then work on it as if sitting there. That computer must run an
SSH server. (On Linux it is usually the package `openssh-server`; on macOS *System Settings, General,
Sharing, Remote Login*; on Windows, WSL needs its own setup.) The Tab5 reaches it over your Wi-Fi, so both
must be on the same network, or connected by [WireGuard](#4-wireguard).

### Log in with a password

```text
tab5 > ssh me@pc.local
```

You can leave out the user (`ssh pc.local` asks "User name on pc.local:") and add a port: `ssh me@pc.local:2222`.
It prints `Connecting to pc.local port 22...`.

**The host key question.** Every SSH server has a key that identifies it. The first time you connect, the Tab5 has
never seen it and shows:

```text
First connection to pc.local. Its ssh-ed25519 key is
  SHA256:...
Trust it and continue? (yes/no)
```

That line is the server's **fingerprint**. If you can, compare it with the one the server shows (on the
server: `ssh-keygen -lf /etc/ssh/ssh_host_ed25519_key.pub`), then type `yes`. The Tab5 saves it. From now on
it checks the server against that saved key, and if it ever differs it refuses with
`THE SERVER'S KEY HAS CHANGED - not connecting.` (see [troubleshooting.md](troubleshooting.md#ssh)).

Then it asks `me@pc.local's password:` (what you type isn't shown). Passwords are never stored.
You are in. `exit` on the server ends the session: `Connection to pc.local closed.` Ctrl+Alt+Del on the Tab5
drops it: `Disconnected.` Ctrl+C while it is still logging in stops that: `Stopped.`

### Log in with a key (no password)

The Tab5 makes its own SSH key, once, the first time you ask:

```text
tab5 > key
```

It prints one line that starts with `ssh-ed25519` and ends with `tab5`. That is the **public** key: it is
meant to be given away. Add it, as one line, to `~/.ssh/authorized_keys` on the server:

```bash
mkdir -p ~/.ssh && chmod 700 ~/.ssh
echo 'ssh-ed25519 AAAA...the line from the Tab5... tab5' >> ~/.ssh/authorized_keys
chmod 600 ~/.ssh/authorized_keys
```

Typing 90 characters by reading them off a screen is easy to get wrong. Easier: connect the Tab5 to your
computer by USB, run `idf.py -p PORT monitor`, type `key` and Enter in that window, then press
**Ctrl+T twice**: the Tab5 prints its screen as text there, and you can copy the line.

After that `ssh me@pc.local` logs in without a question. `key new` replaces the key (it asks first):
servers that knew the old one stop accepting it. The private key never leaves the Tab5.

### Save a server, and connect by itself

```text
tab5 > host add pc me@pc.local
tab5 > ssh pc
tab5 > auto pc
```

`host add NAME user@address[:port]` saves a host (names up to 15 characters); `host` lists them, `host rm NAME`
removes one. `ssh pc` then needs only the name. A user name can have 32 characters and a host name 64; longer ones
are refused (`The user name can have 32 characters at most.`), not cut short.

`auto pc` makes the Tab5 connect to `pc` at once, by itself at every start, and again after a connection drops.
`auto` alone shows the setting. It waits for Wi-Fi and, if the host is behind the VPN, for the tunnel. If it
knows no network in range after 40 seconds, it opens the Wi-Fi screen. A refused login, or a server whose key
doesn't match, ends it too: it would not help to try again. After a drop it tries again after 2 seconds, then less and
less often, up to about every 30. **Any key stops it while it waits**, and you are at the console. `auto off` ends this.
Whenever it stops, it says why and when (`Stopped connecting by itself at 02:54 UTC: a key was pressed.`), so a Tab5
found at its console later tells what put it there.
A session that ends without an error, such as `exit` after a command that worked, returns to the console. One that ends with
an error counts as a drop: `exit` after a failed command, too, and so does a program like Claude
Code that the server restarts. Then a key at the "Connecting" line takes you to the console.

`forget-host pc.local` makes the Tab5 forget a server's saved key, for when you reinstalled the server. It also
takes a saved name: `forget-host pc`.

`host known` lists every server key the Tab5 has saved, from the question at the first connection and from
`host pin`: one line each, with the server's address and port, the key's fingerprint, and `pinned` for a pin.

```text
tab5 > host known
Server keys this Tab5 knows:
  pc.local:22               SHA256:...
  nas.example.com:2222      SHA256:...  pinned
```

A key saved by an older version of Telpher shows `(saved before names were kept)` instead of the address; it gets the
address at its server's next connection.

### Pin a server's key

For a server you rely on, you can give the Tab5 its key in advance instead of answering the question at the
first connection. On the server, print the key:

```bash
cat /etc/ssh/ssh_host_ed25519_key.pub
```

It prints `ssh-ed25519 AAAA... root@server`. On the Tab5, give the first two words to `host pin`:

```text
tab5 > host pin pc ssh-ed25519 AAAA...
Pinned: pc.local port 22 must show ssh-ed25519 SHA256:...
```

Instead of the `AAAA...` part you can also give the fingerprint, `SHA256:...`
(`ssh-keygen -lf /etc/ssh/ssh_host_ed25519_key.pub` prints it). From then on the Tab5 accepts only that key from
that server, never asks, and refuses with `NOT THE PINNED KEY - not connecting.` otherwise. It also asks the server
for that type of key only, so the server can't offer another of its keys instead. `host` and `host known` list
the pins; `forget-host` leaves them alone; `host unpin pc` removes one.

## 4. WireGuard

WireGuard is a VPN: an encrypted tunnel to a network you control, so that a computer at home is reachable
from any Wi-Fi. You need a **WireGuard server that you run** (the *hub*) with a public address or name and
a UDP port. Setting up a hub is outside this guide (see [wireguard.com](https://www.wireguard.com/quickstart/)).
The Tab5 is one more *peer* of that hub.

1. On the Tab5, type `vpn`. It prints `This Tab5's WireGuard public key, for the hub:` and the key (it makes
   one the first time).
2. On the hub, add the Tab5 as a peer with that key and an address of its own, for example `192.0.2.20/32`.
3. Tell the Tab5 its address, the hub's public key, where the hub is, and which network to reach through it:

```text
tab5 > vpn set 192.0.2.20 <the hub's public key> hub.example.com:51820 192.0.2.0/24
tab5 > ping 192.0.2.1
tab5 > host add home me@192.0.2.1
tab5 > auto home
```

Only that network goes through the tunnel (and it has to contain the Tab5's own address). `vpn` afterwards says
`Tunnel to hub.example.com:51820: up. We are 192.0.2.20; 192.0.2.0/24 goes through it.`, and `VPN` in the status bar is
green. `ping` shows `answer from ... in N ms` when it works. The tunnel starts when Wi-Fi is up and waits until the clock is set,
because WireGuard handshakes carry the time.

### A preshared key (optional)

A preshared key is a second, shared secret that WireGuard mixes into each handshake. With one, traffic recorded
today stays unreadable even if the public keys' cryptography (Curve25519) is broken one day, for example by a quantum
computer. SSH has this margin already (ML-KEM). Both sides need the same key, or none at all.

1. On the hub, make one: `wg genpsk` prints 44 characters ending in `=`.
2. Put it in the hub's config, in the Tab5's `[Peer]` section, next to its `PublicKey`:

   ```text
   [Peer]
   PublicKey = <the Tab5's public key>
   PresharedKey = <what wg genpsk printed>
   AllowedIPs = 192.0.2.20/32
   ```

   and reload it (with `wg syncconf`, or by restarting the interface).
3. Give the Tab5 the same key. `vpn psk` asks for it and doesn't show what you type, as with a passphrase:

```text
tab5 > vpn psk
Preshared key (as wg genpsk printed it):
```

Typed after the command instead (`vpn psk KEY`), the key would be on the screen, in its history and in the list
that Up brings back: the Tab5 refuses it, clears the screen and drops the line. A key that is not 32 bytes in
base64 is refused, so a typing mistake changes nothing.

`vpn` then says `With a preshared key.`; the key itself is never shown. It is kept like the Tab5's private key: behind
the passphrase, if there is one (`vpn psk` asks for that first). `vpn psk off` removes it (remove `PresharedKey` on the
hub too). If the two keys differ, the tunnel doesn't come up: `vpn` says `no answer`, as with a wrong public key.

**Before going back to an older version** (`update back`, or an older image over USB): versions before
`20261219.154216` (0.2.0 among them; `info` shows which one runs) know no preshared key. They start the tunnel
without it, and the hub refuses it. If updates come through the tunnel, such a version can't fetch one either,
and it has no `vpn psk off`: only USB helps then. So first `vpn psk off` and remove `PresharedKey` on the hub.
`vpn` and `update back` remind you of it ([updates.md](updates.md)).

## 5. The passphrase

```text
tab5 > passphrase set
```

encrypts this Tab5's SSH and WireGuard private keys (and the WireGuard preshared key, if there is one).
From then on it asks for the passphrase at every start, before `auto` connects. Ctrl+C skips it, and
`auto` this time too: the console works, and the question comes back when a key is needed.
Passwords for `ssh` are never stored. Other commands: `passphrase` (unlock, or see if there is one),
`passphrase off` (store the keys without one again; asks for the passphrase), `passphrase forget`.

Choose a good one (8 to 128 characters, and 12 or more is better: shorter ones are accepted with a warning;
five random words are good): somebody who has the Tab5 can
copy the encrypted keys and try passphrases on a fast computer. Nobody can recover it. If you forget it,
`passphrase forget` deletes the keys, the saved hosts with their known and pinned keys, `auto`, the
`claude` host and folder, `voice`, and the update host (`update from`): you add the new keys to your servers and
the hub, and set those again. The VPN settings stay. Checking it takes the Tab5
about three seconds, on purpose. (A passphrase set with an earlier version of this firmware is made as strong as a new one
the next time you unlock it, which takes a few seconds longer once.)

### Wrong guesses wait

After a wrong passphrase the next guess has to wait: 2 seconds, then 4, 8, 16, 32 and at most 60. The Tab5 says
`Wrong guesses make the next one wait: 8 s...`. The count is kept in flash, so restarting the Tab5 does not
start it again, and it applies to every question for the passphrase, also to somebody typing over the USB cable. The
right passphrase resets it. If the settings memory is [full](troubleshooting.md#settings-memory-full), the count can't
be saved, and the first guess after a start waits 60 seconds too.

### Lock again

Unlocked keys stay unlocked until you lock them:

```text
tab5 > lock
```

The screen shows only `Locked` and `Passphrase:`; every key goes to that question, until the right passphrase is typed
(Backspace corrects, Ctrl+U or Ctrl+C starts again). The Tab5 locks itself like this after **15 minutes without a key
press**, if there is a passphrase:

```text
tab5 > lock after 5       lock after 5 minutes (1 to 999)
tab5 > lock after off     never by itself
tab5 > lock after         what it is now
```

Without a passphrase `lock` says so and does nothing. Changing `lock after` asks for the passphrase.

What goes on while it is locked:

- **An SSH session that is open keeps running underneath** (a Claude Code session, too), but no key reaches it and
  its picture is not drawn. After you unlock you are back in it. It is not ended, so that it survives a pause.
  If it ends or drops while locked, the Tab5 can't log in again with its key until you unlock: `auto` waits for that.
- The screen dims to a tenth of your brightness (5% at the least), so it saves the battery. A key lights it
  again for 10 seconds, enough to type the passphrase; it is at your brightness again once unlocked.
- The text size and brightness keys still work: the brightness you choose is kept, and the lock screen dims to a
  tenth of that. Touch does nothing.
- The text size and brightness keys still work. The scroll keys and touch do nothing.
- If the session asks for you, the lock screen shows the orange ` ✻ ` above `Locked`, without anything of the session.
- The **WireGuard tunnel keeps running**: its key stays in the Tab5's memory. `lock` removes the means of
  unlocking the keys again (the SSH key, a new tunnel), not the tunnel that is up.
- The screen dump over USB (Ctrl+T) is silent while locked.

### What needs the passphrase

With a passphrase, these ask for it first (once the Tab5 is unlocked they don't ask again): `host add`, `host rm`,
`host pin`, `host unpin`, `forget-host`, `auto NAME`, `auto off`, `claude user@host`, `voice NAME`, `voice off`, `update from`, `update back`,
`lock after`, `key`, `key new` and `vpn`. They decide whom the Tab5 trusts or where code comes from, or use its keys,
so somebody who finds it with the console open (Ctrl+C at the passphrase question) can't change or use them.
If you press Ctrl+C there, you see `Nothing has changed.`, except for `host pin`, `host unpin`, `key`, `key new`
and `vpn`: they say `The keys stay locked.` and that `passphrase` asks again. `passphrase set`, `passphrase off` and
`usb keys on` ask for the passphrase you have now, also when unlocked.
`host` and `host known` only show what is saved, and don't ask. `ssh` to a new server works while locked, but its key
is not saved: you are asked again the next time.

`passphrase` says `What is stored about the passphrase is damaged` if the saved lock can't be read. The keys can't be
opened then, and nothing is stored without a lock in the meantime; `passphrase forget` starts over with new keys.

### Typing over USB

With the Tab5 connected by USB, a program on that computer can type on it (this is how `test/deck.py` works) and
read its screen (Ctrl+T). If you don't want that:

```text
tab5 > usb keys off
```

stops it: nothing typed over the cable is accepted, and the screen can't be read over it. The keyboard works as before.
To switch it on again, type `usb keys on` on the Tab5's keyboard; with a passphrase it asks for it. `usb keys` says which it is.
This doesn't keep somebody out who has the Tab5 in hand: flashing over USB still works (see [SECURITY.md](../SECURITY.md)).

## 6. Claude Code

[Claude Code](https://claude.com/claude-code) needs a full computer, so `claude` connects to one over SSH and starts it
there:

```text
tab5 > claude me@pc.local ~/projects/demo
tab5 > claude
```

The first line saves where, the second reconnects later. Instead of `user@host` you can give the name of a saved host (`claude pc ~/projects/demo`). That computer needs an SSH server, Claude Code, and ideally tmux:
then the session goes on when the Tab5 loses its connection, and the next `claude` continues where you were. If Claude Code
isn't installed there, you see `Claude Code is not installed here.` Folder names may only have letters, digits and `~ / . _ -`.

**When Claude needs you.** A program can ask for attention with the escape sequence that other terminals turn into
a desktop notification, OSC 9 (`ESC ] 9 ; text ESC \`) or OSC 777, or by ringing the terminal bell. The Tab5 then
shows an orange ` ✻ ` in the status bar and on the lock screen, and lights the keyboard's right light, until you press
a key in the session. The text is thrown away unread, and the mark comes on at most once a second. The bell counts
only when nobody has typed for two seconds: a shell rings it when Tab finds nothing, vim at an Esc too many, and
then you are there anyway.

Claude Code can ring the bell when it is done or waits for you: in its `/config`, choose the terminal bell for
notifications. tmux passes bells on, so this works inside tmux too. Claude Code can also send OSC 9 from a
[hook](https://docs.claude.com/en/docs/claude-code/hooks) when it stops or needs input. tmux doesn't pass that
sequence on, so the hook must write it to the terminal of the SSH session itself, not to the one tmux gives Claude Code.

### Talk instead of typing

Claude Code's `/voice` can hear you instead of reading what you type. The Tab5's two microphones then go to the
computer that runs Claude Code, but only to the one you name, and only while you hold a key:

```text
tab5 > voice pc
In sessions to pc, hold Ctrl+Space and speak: it hears you while you hold it.
```

`pc` must be a saved host with a user name (`host add pc me@pc.local`). With a passphrase, `voice NAME` and
`voice off` ask for it. `voice` alone shows the setting.

In a session to that host, hold **Ctrl+Space** on the Tab5's keyboard and speak; let go when you are done. The order
doesn't matter: if the space bar goes down first, one space goes out before it starts. While you
hold it, `MIC` is on red in the status bar, and the Tab5 sends meta+k (Esc k) to the session at an even pace and
what the microphones hear on a second channel of the same session, to the command `voice` on that computer. Claude
Code puts what you said in its prompt; Enter is still yours to press. The microphone is closed again when you let
go, after 30 seconds, and when the Tab5 locks. It is never open in other sessions, at the console, or while locked,
and keys typed over USB can't open it (the Tab5 can't tell when they are let go). In other sessions Ctrl+Space is
what it always was. In sessions to the voice host, Alt+K typed by hand is held back, so it doesn't start listening.

The computer needs two things, set up by whoever runs it ([design-voice.md](design-voice.md#on-the-hub-for-the-hub-admin-not-telpher)):
a command `voice` that plays what comes on its input into a microphone Claude Code listens to, and in Claude Code,
`/voice` in hold mode with meta+k bound to `voice:pushToTalk`. If it has no `voice`, the status bar says `MIC refused`
for 3 seconds and the session goes on; the Tab5 doesn't ask again in that session.

If that computer is Windows with WSL in "mirrored" network mode, its firewall
blocks connections to WSL until you allow the port, in PowerShell as administrator:

```powershell
New-NetFirewallHyperVRule -Name tab5-ssh -DisplayName "SSH from the Tab5" -Direction Inbound `
  -VMCreatorId '{40E0AC32-46A5-438A-A0B2-2B479E8F2E90}' -Protocol TCP -LocalPorts 22 `
  -RemoteAddresses <the Tab5's address>
```

## 7. Updates

New versions can be installed over the network, from your own server: [updates.md](updates.md). The Tab5
you flash yourself over USB is the starting point; `update` needs the signing key from
[getting-started.md](getting-started.md#7-the-update-key-recommended).

## The text size and the screen

`font +` and `font -` change the text size (also Ctrl+Alt with `+` and `-`). `clear` empties the screen, `restart` starts the Tab5 again.
`info` prints the screen size in characters and the font.
