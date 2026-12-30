# Design: talking to Claude Code on the hub

Status: decided (see the end), checked on the board where it could be, and
built: `main/voice.c` (the microphone), `main/talk.c` (when meta+k goes out),
the second channel in `main/ssh.c`, and the `voice` setting in `main/shell.c`.
Tried end to end on 2026-12-29: a sentence spoken on the Tab5, on the first press
of a session, came out right in Claude Code's prompt on the hub and waited for
Enter, at 37.5 dB and no extra gain on the hub.

## What it does

You hold a key on the Tab5 and speak. Claude Code's `/voice` on the hub hears you
and puts what you said in its prompt, so long messages don't have to be typed on
the small keyboard.

The hub side was shown to work on 2026-12-21: Claude Code `/voice` running as
user `tab5`, with no real microphone, took its sound from a PulseAudio null sink
(`telpher_mic`) through a mono source made from it (`telpher_src`, the default
source). Speech played into the sink while space was held came out as the right
sentence. On the hub, Claude Code stays in hold mode, with **meta+k** bound to
`voice:pushToTalk`: listening starts at the first one, with no warm-up and no
stray characters, and Enter stays yours to press. So all the Tab5 has to do is:

1. send meta+k (the bytes ESC k) to the session, again and again at an even
   pace while the key is held, and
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
  `bsp_audio_init()` is called with our own I2S config, 16 kHz and stereo, before
  `bsp_audio_codec_microphone_init()`; the board package's default is one
  channel at 48 kHz.
- The two microphones are the I2S left and right channels (the ES7210's MIC1
  and MIC2). Mono is their average: for a voice they carry nearly the same
  signal, and the room noise in them is less alike, so the average is a little
  clearer than either one.
- Gain: 37.5 dB, the chip's highest. If the hub's transcription comes out wrong
  in the first end-to-end test, about +6 dB more in software, keeping the peaks
  below clipping.
- Raw PCM, no compression. 32 KB a second is small for Wi-Fi and the tunnel.
  Opus would cut it to about 3 KB a second, but it needs an encoder on the Tab5
  and a decoder on the hub, which is not worth it at this size.
- A new file, `main/voice.c`, with a capture task at a priority below the
  keyboard's. It reads 20 ms pieces (640 bytes) into a 16 KB stream buffer
  (half a second) only while the key is held. Otherwise the chip is idle and
  nothing is read.

### Push-to-talk

The Tab5 Keyboard reports presses and releases, so the Tab5 knows exactly when
a key is held. The key is **Ctrl+Space**. When it goes down:

1. the microphone is opened, and the first 300 ms are dropped: the chip starts
   with a loud burst of about 150 ms;
2. then the session gets meta+k, and the sound goes to the hub, both at once.
   Listening starts on the hub at that first meta+k, so it doesn't begin with
   silence, and no word is cut off: you start talking a moment after pressing
   anyway;
3. meta+k follows again after 400 ms and then every 33 ms, from a timer on the
   Tab5, written to the session as soon as it is due;
4. the status bar shows `[MIC]`.

Letting go stops all of it at once; the hub ends the recording when meta+k
stops coming. The capture task looks at the keys and the lock itself, for every
20 ms piece: the shell's task may be waiting for the hub just then, and a hub
that takes its time must not keep the microphone open.

The pace matters. Measured on the hub: a gap of 150 ms in the repeats is fine,
one of 300 ms counts as letting go, and in hold mode the words after it are
lost. So the repeats are never sent in bursts, and nothing on the Tab5 may hold
up `pump()` for that long while the key is down. Gaps on the network (Wi-Fi,
the tunnel) can't be helped; `[MIC]` stays up, and you see in Claude Code when
listening has stopped.

The space bar alone would have been simpler, but then the microphone would be
live whenever space is held, for example while typing in an editor. Held spaces
also leave stray spaces in the prompt after a short press, which meta+k doesn't.

In a session to the voice host, **Alt+K typed by hand is held back**: it sends
the same ESC k, so it would start listening. Only push-to-talk sends it there.
In other sessions and on the console, Alt+K works as before.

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
| Internal RAM | measured: 8 KB while the microphone is open (the I2S, RX only, with its DMA buffers; the chip's drivers), given back at once; the ring and the task's stack are in PSRAM | about 80 KB free in a hub session (see below) |
| CPU | DMA brings the sound; the task copies 640 bytes every 20 ms; SSH encrypts 32 KB a second with ChaCha20-Poly1305. Well under 5 % of one core | |
| Network | about 35 KB a second while talking, with SSH and WireGuard overhead; nothing otherwise | |
| Flash | the ES7210 and I2S drivers: tens of KB | |

The terminal (libvterm) and WireGuard are not touched. The bootloader isn't
either, so its 24 KB limit doesn't come into it.

### Checked on the board (2026-12-28)

With a temporary test command (not in main):

- The I2S runs at 16 kHz: 16,016 samples a second over 5 s.
- Left and right are the two microphones. Quiet room: about -48 dBFS, 0.31
  alike. A voice: 0.97 alike.
- Speech at typing distance at 37.5 dB gain: about -28 dBFS RMS, peaks about
  -8 dBFS. At 30 dB it was about -55 dBFS, too quiet.
- The first 150 ms after opening is a loud burst (about -27 dBFS); hence the
  300 ms that are dropped.
- Wi-Fi and the tunnel stayed up while it recorded. Nothing else uses the I2S
  (the speaker's codec is never started).

With the firmware itself (PR #63), in a session to the hub:

- The first build kept the ring and buffers in internal RAM (22 KB): the Wi-Fi
  chip's driver could no longer get its 30 KB receive buffer, and the Tab5
  restarted every 5 s. Now they are in PSRAM.
- Even then, a session to the hub left only about 40 KB of internal RAM free,
  and the Wi-Fi driver ran short of it for sending at start-up already. The 8 KB
  of an open microphone starved it: the session froze and dropped. ESP-IDF's
  `malloc()` takes internal RAM first for anything up to 16 KB; with
  `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=2048` (in `sdkconfig.defaults`) the rest
  goes to PSRAM, and about 80 KB stay free in a session, with no shortage.
- Pressed together, the keyboard often reports the space bar 5 to 75 ms before
  Ctrl. So the press is the moment both are down, in either order (the space
  then goes out once as a plain space), not a Ctrl+Space key.
- The hub without `voice` refuses it within 50 ms; `MIC refused` shows, and the
  session goes on.
- With the hub's `voice` in place (`pacat --latency-msec=30` into `telpher_mic`;
  without that option pacat held about 2 s back): the first press of a session
  opened the channel and was heard in full. The hub's tests found that a fresh
  pacat can be 0.2 to 0.95 s late; opening the channel when the session
  connects would avoid that, if first presses turn out short.

Measured on the hub (by the hub's session, with a test microphone fed the same
way): hold mode with meta+k starts listening at the first one; held spaces work
too but need about 0.8 s and leave stray spaces after a short press; tap mode
sends every dictation of 3 or more words at once, which is why it isn't used.

## On the hub (for the hub admin; not telpher)

- The Tab5's key is limited by a forced command to `tmux attach` and the two
  update fetches. One more case for `SSH_ORIGINAL_COMMAND` = `voice`:
  `exec pacat --playback --device=telpher_mic --format=s16le --rate=16000 --channels=1`
  (or `pacat --raw`), which reads what the Tab5 sends from stdin.
- The `telpher_mic` sink and `telpher_src` source must exist whenever user tab5
  runs Claude Code, for example from a user service, not only in a test.
- Claude Code for user tab5: `voice` in hold mode, and meta+k bound to
  `voice:pushToTalk` in the Chat context of `~/.claude/keybindings.json`.
- The owner of the Tab5 has to approve the change to the key's forced command.

## Tests

- PC: `talk_unit()` in `test/host_test.c` for `talk.c` and the key (the pace of
  meta+k, waiting for the microphone, the 30 s limit and no restart while still
  held, stopping when the microphone stops, Alt+K held back, Ctrl+Space only
  from the Tab5's keyboard) and the `MIC` marks in the status bar;
  `test/shell_test.c` for the `voice` setting, the passphrase, `forget` and the
  lock; `test/voice_unit.c` for `voice.c` with a faked chip (letting go, the lock
  and the 30 s limit each stop it, with nobody calling `voice_stop()`, and nothing
  after that is kept). The real chip is checked on the board only.
- `test/ssh.sh`: a real sshd with a `voice` command that keeps what arrives: the
  sound comes on the second channel as sent, meta+k and nothing else on the
  terminal's; Ctrl+Space not held is still NUL; Alt+K held back only in a voice
  session; no `voice` on the server: refused once each press, nothing typed,
  the session goes on.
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
4. ~~Held spaces, or a key the hub binds?~~ Decided: hold mode on the hub with a
   bound key (option B of the hub's tests). Enter stays manual.
5. ~~Which key sequence?~~ Decided: meta+k (ESC k), with Alt+K typed by hand
   held back in sessions to the voice host.
