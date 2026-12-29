# Design: the Tab5 reads Claude Code's replies aloud

Status: decided (see the end), not built. The speaker is not yet checked on
the board.

## What it does

When Claude Code on the hub finishes a reply, the Tab5 reads it aloud on its
own speaker. Together with [push-to-talk](design-voice.md) this lets you talk
to Claude and listen to it, without reading the small screen.

- Only the prose of a reply is read. Code blocks, tables and long paths are
  left out (said as "code omitted"), and a reply stops after about a minute.
- It reads every reply while `speak on` is set, in sessions to the `voice` host.
  `speak off` ends that.
- Any key stops the reply being read, and only stops it: that key doesn't go
  to the session (an Esc meant to silence it doesn't interrupt Claude). A new
  reply cuts off the one before.
- Ctrl+Alt+Left and Ctrl+Alt+Right turn the volume down and up while it
  speaks; the level is saved.
- Silent while locked: the lock stops speech under way, and nothing plays until
  you unlock.

## On the hub

The speech is made on the hub, by a local text-to-speech program (for example
[Piper](https://github.com/rhasspy/piper), offline). The replies don't leave
your machines.

1. A Claude Code `Stop` hook for user `tab5` takes the reply just finished from
   the session's transcript, keeps the prose, and cuts it at about a minute
   (about 150 words).
2. It hands the text to the TTS program, whose sound (raw 16-bit mono PCM) goes
   to whatever `speak` process the Tab5 has open. With none open, nothing is
   made.
3. `speak` is one more case in the Tab5 key's forced command, like `voice`.

All of this is for the hub admin, with the owner's approval; telpher only
defines what `speak` sends (below).

## On the Tab5

### The way here

The Tab5 accepts no channels opened by a server (`refuse()` in `ssh.c`), and
that stays. So the Tab5 opens the channel itself: when a session to the `voice`
host starts and `speak on` is set, `ssh.c` opens a second channel (a third, with
push-to-talk) and runs `speak` there. It stays open for the session, so the
first reply isn't late.

What comes on it, from an untrusted server, is in pieces:

```
u16 length (little-endian), then that many bytes of PCM     a piece of a reply
u16 0                                                       the end of a reply
```

A length above 4096, or an odd one, ends the channel (and `speak` for this
session). The Tab5 writes one byte back, `s`, when a key stops a reply; the hub
stops making it and sends the end. The parser goes into a fuzz target, like the
other formats from servers.

The rate is 16 kHz, the same as the microphone, unless the board check shows
22.05 kHz (Piper's own) sounds clearly better.

### Playing

- A task of its own (like `voice.c`'s) plays from a ring of about 2 s in PSRAM.
  The I2S line and the ES8388 chip are set up at the start of a reply and taken
  down after it, as for the microphone: internal RAM is short.
- The microphone and the speaker share one I2S line, so they take turns. Pressing
  Ctrl+Space stops a reply first (it is a key), then opens the microphone.
- The status bar shows `SPK` while it speaks, and the level for a moment when
  it changes.
- The volume has a ceiling that protects the speaker and your ears, set from
  the board check.

### When it is not allowed

- Only in sessions to the `voice` host, which takes the passphrase to set.
  `speak on` and `speak off` don't: they only let that host play sound.
- Never while locked; never at the console.
- A server can only make sound, at a volume the Tab5 sets. It can't open the
  channel or set the volume, and it sends nothing to the screen this way.

### Cost (estimates, until the board check)

| | Estimate |
|---|---|
| Internal RAM | the I2S's DMA buffers (TX), about 5 KB, while speaking only |
| PSRAM | the ring, about 64 KB, and the task's stack |
| Network | about 32 KB/s while a reply is read (16 kHz); nothing otherwise |
| Flash | the ES8388 driver from `esp_codec_dev`, a few KB |

## The board check (next)

A temporary command (not in main), as for the microphone:

- Does the speaker start with our own TX-only I2S channel and the ES8388 set up
  as `bsp_audio_codec_speaker_init()` does? What does it need from
  `bsp_feature_enable(BSP_FEATURE_SPEAKER)`?
- Speech at 16 and at 22.05 kHz: is the difference worth it?
- Which volume range is useful, where it distorts, and how much it hisses when
  idle (so the chip is off between replies).
- Internal RAM taken while playing, with Wi-Fi and a session up.

## Tests

- PC: the piece parser (lengths, the end, too long, odd, cut off), the stop
  byte, the volume keys only while speaking, the lock, `speak on/off` in
  `test/shell_test.c`, the `SPK` mark in the status bar.
- Fuzz: the piece parser (`test/libfuzzer/`).
- `test/ssh.sh`: a `speak` script on the real sshd sends two replies; the second
  cuts off the first; a key sends `s`; a bad length ends the channel and the
  session goes on.
- On the board: a reply is read, a key stops it, the lock stops it,
  Ctrl+Space stops it and records.

## Documents to change

`README.md`, `docs/using.md` (`speak`, the volume keys, `SPK`),
`docs/how-it-works.md`, `docs/threat-model.md` (a new flow from the server to
the speaker), `SECURITY.md`, `CHANGELOG.md`.

## Decisions (2026-12-29)

1. What is read: Claude Code's replies.
2. Where the speech is made: on the hub, streamed to the Tab5.
3. How much: the prose, with code and tables left out, about a minute at most.
4. When: every reply while `speak on`; any key stops it.
5. Locked: silent.
6. The volume: Ctrl+Alt+Left/Right while it speaks, saved.
7. The same host as `voice`; `speak on/off` without the passphrase.
8. The key that stops a reply only stops it; it doesn't go to the session.
9. Still open: which voice (from samples made on the hub).
