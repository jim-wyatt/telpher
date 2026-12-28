# Design: talking to Claude Code on the hub

Status: proposal, for review; the three open questions are decided (see the end).
Nothing here is built yet.

## What it does

You hold a key on the Tab5 and speak. Claude Code's `/voice` on the hub hears you
and puts what you said in its prompt, so long messages don't have to be typed on
the small keyboard.

The hub side was shown to work on 2026-12-21: Claude Code `/voice` running as
user `tab5`, with no real microphone, took its sound from a PulseAudio null sink
(`telpher_mic`) through a mono source made from it (`telpher_src`, the default
source). Speech played into the sink while space was held came out as the right
sentence. So all the Tab5 has to do is:

1. send held-space key events to the session, as a held space bar does, and
2. at the same time, send what its microphone hears to the hub, into that sink.

## On the Tab5

### The microphone

The Tab5's microphones go through an ES7210 audio chip, unused today. The board
package already supports it: `bsp_audio_codec_microphone_init()` sets up the
chip over the I2C bus we already use and an I2S channel for the sound, and
`esp_codec_dev_read()` reads it. `esp_codec_dev` is already in the build, and
`sdkconfig.defaults` already sets the I2C option it needs.

- Format: **16 kHz, mono, signed 16-bit little-endian** (s16le), 32 KB a second.
  That is what speech recognition expects, and it needs no conversion on the hub.
  `bsp_audio_init()` is called with our own I2S config at 16 kHz; the board
  package's default is 48 kHz.
- Raw PCM, no compression. 32 KB a second is small for Wi-Fi and the tunnel.
  Opus would cut it to about 3 KB a second, but it needs an encoder on the Tab5
  and a decoder on the hub, which is not worth it at this size.
- A new file, `main/voice.c`, with a capture task at a priority below the
  keyboard's. It reads 20 ms pieces (640 bytes) into a 16 KB stream buffer
  (half a second) only while the key is held. Otherwise the chip is idle and
  nothing is read.

### Push-to-talk

The Tab5 Keyboard reports presses and releases, so the Tab5 knows exactly when
a key is held. While the push-to-talk key is down:

- the session gets held-space events: a space, and then repeats as for any held
  key (the first after 400 ms, then every 33 ms, as `keymap.c` does today);
- the capture task runs, and the sound goes to the hub;
- the status bar shows `[MIC]`.

Letting go stops all three at once.

The key is **Ctrl+Space** (decided). The space bar alone would be simpler, as
it already sends held-space events, but then the microphone would be live
whenever space is held, for example while typing in an editor.

Today Ctrl+Space sends a NUL byte to the session (`term_key()` in `term.c`),
which Emacs uses to set the mark. In a session to the voice host it becomes
push-to-talk instead; Ctrl+2 still sends NUL there, and other sessions keep
Ctrl+Space as it is.

Push-to-talk works **only from the Tab5's own keyboard**. Keys typed over USB
can't do it: usbkeys has no releases, and a computer on the cable must not be
able to switch on the microphone.

### The way to the hub

The sound goes on a **second channel in the same SSH session**, not in a session
of its own:

- When push-to-talk is first used, `pump()` in `ssh.c` opens a second channel on
  the session it already has and runs `voice` there (`ssh_channel_request_exec`).
  It stays open for the rest of the session, so later presses don't wait for it.
- `pump()` writes what the stream buffer holds to that channel each round. It
  already wakes at least every 10 ms, and a piece is 20 ms long.
  libssh is used from this one task only, as today.
- If the hub reads too slowly (the channel's window is full), the oldest sound is
  dropped, never the terminal's keys. A press longer than about 30 s is cut off
  (`[MIC]` goes away), so a key stuck down can't stream for ever.
- If the hub refuses `voice` or can't run it, the status bar says so for a few
  seconds (`[MIC refused]`), and the session goes on as before.
- No new login, key or host check: the server is the one the session is already
  connected to, and it is checked as now.

This needs nothing new in the firmware's crypto, and the sound is encrypted
like everything else in the session (and inside WireGuard when through the hub).

### When it is not allowed

- Only in a session to the host named in a new setting, `voice HOST` (off by
  default). Setting it takes the passphrase, like `auto` and `update from`, so
  someone at an unlocked console can't point the microphone at their own server.
- Never while locked. The lock stops a stream under way first, the same way
  `keys_lock()` takes the keys.
- Not on the console, and not in a session to any other server.

### Cost

Measured numbers come later, from the board; these are estimates.

| | Estimate | Today (from `info`) |
|---|---|---|
| Internal RAM | 16 KB stream buffer (could go in PSRAM), about 3 KB I2S DMA, 3 KB task stack: about 22 KB | 193 KB free |
| CPU | DMA brings the sound; the task copies 640 bytes every 20 ms; SSH encrypts 32 KB a second with ChaCha20-Poly1305. Well under 5 % of one core | |
| Network | about 35 KB a second while talking, with SSH and WireGuard overhead; nothing otherwise | |
| Flash | the ES7210 and I2S drivers: tens of KB | |

The terminal (libvterm) and WireGuard are not touched. The bootloader isn't
either, so its 24 KB limit doesn't come into it.

### To find out on the board first

- How the ES7210's channels are laid out on the Tab5 (it can take 4
  microphones), which one to use, and what gain gives a clear voice.
- Whether running the I2S at 16 kHz bothers anything else on that bus, such as
  the speaker's codec, which we don't use.
- Whether Claude Code reacts to our held-space events within the first 400 ms,
  or needs the first repeat sooner.

## On the hub (for the hub admin; not telpher)

- The Tab5's key is limited by a forced command to `tmux attach` and the two
  update fetches. One more case for `SSH_ORIGINAL_COMMAND` = `voice`:
  `exec pacat --playback --device=telpher_mic --format=s16le --rate=16000 --channels=1`
  (or `pacat --raw`), which reads what the Tab5 sends from stdin.
- The `telpher_mic` sink and `telpher_src` source must exist whenever user tab5
  runs Claude Code, for example from a user service, not only in a test.
- The owner of the Tab5 has to approve the change to the key's forced command.

## Tests

- PC: `test/voice_unit.c` for `voice.c` (the stream buffer, dropping the oldest
  sound, the 30 s limit, stopping at the lock, and no start from USB keys),
  with stand-ins for `esp_codec_dev` as for the other drivers.
- `test/ssh.sh`: `test/ssh_server.c` takes a second `exec voice` channel on the
  same session and checks the bytes that arrive.
- On the board: hold the key and say a sentence; it must come out in Claude
  Code's prompt. Also record on the hub with `parec` to listen to what arrives.

## Documents to change

`README.md` and `docs/using.md` (the `voice` setting and the key),
`docs/how-it-works.md` (`voice.c`), `docs/threat-model.md` (a new asset: the
room's sound; who can switch the microphone on and how that is limited),
`SECURITY.md`, `CHANGELOG.md`.

## Decisions (2026-12-28)

1. ~~Which push-to-talk key?~~ Decided: Ctrl+Space.
2. ~~Which host may get the microphone?~~ Decided: a `voice HOST` setting, off
   by default, behind the passphrase.
3. ~~How does the Tab5 say the hub refused `voice`?~~ Decided: in the status
   bar only. `[MIC]` turns into a short mark such as `[MIC refused]` for a few
   seconds; nothing is written over the session's screen.
