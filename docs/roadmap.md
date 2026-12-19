# Roadmap

What this project plans to do in the next year (to the end of 2027), and what it
does not plan to do. It is a direction, not a promise: there is one maintainer,
and plans change. Changes go into [CHANGELOG.md](../CHANGELOG.md) when they ship.

## Planned

- **Tests for the rest of the firmware.** The PC tests cover nearly all of the
  files they build, but those are about 40% of the firmware's code. Next: the
  console's commands (`shell.c`), updates and the network code, on the PC with
  small stand-ins for ESP-IDF, until 80% of the code is tested. In progress.
- **OpenSSF Best Practices silver**, then gold where one maintainer can meet it.
  In progress.
- **A camera feature.** Take a photo and send it to a Claude session, only when you
  press a key. The camera never sends anything by itself. Planned; not started.

## Done

Shipped on the main branch; the next release carries them.

- **A "Claude needs you" mark.** When Claude Code on the server asks for your
  attention (OSC 9 or OSC 777), the Tab5 shows an orange ✻ in the status bar and on
  the lock screen, and lights the keyboard's right light.
- **Scrolling the terminal history by touch**, besides Sym + Aa + up/down.
- **Reproducible builds.** Building the same source twice gives the same image, so
  that anybody can check a release against its source.
- **A threat model** ([threat-model.md](threat-model.md)): who could attack the Tab5,
  from where, what stops them, what remains, and the known gaps.

## Not planned

- **Updating the Wi-Fi chip's firmware** (the ESP32-C6). If an update of it fails,
  there is no way back, and the chip would be lost. The Tab5 keeps the firmware it came with.
- **Automatic screen rotation.** The keyboard makes one way of holding the Tab5
  practical, so the screen stays in landscape (`flip` turns it upside down).
- **IPv6.** Left out on purpose, to keep the network code small. Networks must have IPv4.
- **Other boards.** The code is written for the Tab5 and its keyboard.

Want something on this list, or off it? Open an issue and say why
([CONTRIBUTING.md](../CONTRIBUTING.md)).
