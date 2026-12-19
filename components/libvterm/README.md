# libvterm

Copy of <https://github.com/neovim/libvterm> (commit
`934bc2fbf21800ac3458a499df8820ca5fb45fd3`), MIT licensed (`LICENSE`). Only the sources needed
for the library are included; `CMakeLists.txt` makes it an ESP-IDF component.

Five changes:

- The "dim" text attribute (SGR 2), which upstream ignores and programs such as
  Claude Code use for hints. Search for `VTERM_ATTR_DIM`.
- Scrolling swaps row numbers instead of copying the whole screen, which is
  slow in the Tab5's PSRAM. Search for `rowmap` in `src/screen.c`.
- Resizing resets the scroll region, as in xterm. Upstream keeps it, and a region
  outside a screen that got smaller made scrolling write out of bounds.
- Output from a hostile or broken program can no longer write out of bounds,
  hang or stop the terminal. Search for `HARDENED`; `test/run.sh fuzz` checks it.
- The DECRQSS request (`src/state.c`) no longer shifts a possibly negative `char`,
  which is undefined behaviour where `char` is signed, as on a PC.
