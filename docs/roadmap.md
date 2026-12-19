# Roadmap

What this project plans to do in the next year (to the end of 2027), and what it
does not plan to do. It is a direction, not a promise: there is one maintainer,
and plans change. Changes go into [CHANGELOG.md](../CHANGELOG.md) when they ship.

## Planned

- **A "Claude needs you" mark.** When Claude Code on the server asks for your
  attention (it sends the terminal codes OSC 9 or OSC 777 for that), the Tab5 shows
  a mark in the status bar. In progress.
- **Scrolling the terminal history by touch.** Today you scroll back with
  Sym + Aa + up/down. In progress.
- **Reproducible builds.** Building the same source twice gives the same image, so
  that anybody can check a release against its source. In progress.
- **A threat model.** A written description of who could attack the Tab5, from
  where, and what stops them. It will go next to [security.md](security.md). Not started.
- **A camera feature.** Take a photo and send it to a Claude session, only when you
  press a key. The camera never sends anything by itself. Planned; not started.

## Not planned

- **Updating the Wi-Fi chip's firmware** (the ESP32-C6). If an update of it fails,
  there is no way back, and the chip would be lost. The Tab5 keeps the firmware it came with.
- **Automatic screen rotation.** The keyboard makes one way of holding the Tab5
  practical, so the screen stays in landscape (`flip` turns it upside down).
- **IPv6.** Left out on purpose, to keep the network code small. Networks must have IPv4.
- **Other boards.** The code is written for the Tab5 and its keyboard.

Want something on this list, or off it? Open an issue and say why
([CONTRIBUTING.md](../CONTRIBUTING.md)).
