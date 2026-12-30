# Working on Telpher

Console, SSH client and WireGuard for the M5Stack Tab5 (ESP32-P4, ESP-IDF v6.1.1).
`README.md` is for users, `docs/how-it-works.md` says which file does what.

- Build: `. ~/esp/esp-idf/export.sh && idf.py build`.
- Before every commit: `test/run.sh`, `test/run.sh fuzz`, `test/update.sh`,
  `test/vault.sh`; after changes to `main/ssh.c`, `main/vault.c` or `main/term.c`
  also `test/ssh.sh`; after changes to `components/mldsa` also `test/mldsa.sh`.
  Before a push also `test/fuzz.sh` (libFuzzer, a minute; `test/fuzz.sh TARGET FILE`
  repeats a crash).
  `uvx pre-commit install` once per clone makes the hooks run by themselves
  (gitleaks, private words, actionlint, zizmor, shellcheck, ruff, cppcheck,
  clang-format on changed lines, fast tests; the slow tests above run before a
  push); `uvx pre-commit run --all-files` runs them by hand.
- Site: `uv run site/build.py` writes `_site/`, `python3 site/check.py` checks it
  (CI job `site`; `pages.yml` deploys when `site/` or `README.md` change on main, or by hand).
- Coverage: `tools/coverage.sh [HTML-DIR]` runs the PC tests with coverage (CI job `coverage`).
- On the board: `test/deck.py 'info\r'` types over USB and prints the screen.
  Arguments like `@2` wait. It must be at its console, not in a session.
- Install: `idf.py flash` over USB, or `tools/publish.py "what is new"` and then
  `update` on the Tab5.
- `main/update_key.h` (Ed25519) and `main/update_key_pq.h` (ML-DSA-65) are local
  and ignored by git; an update needs both signatures. A build without them
  can't install updates: never install one like that on a Tab5 that is updated
  over the network. With only one of the two the build stops.
- `app_notes` in `main/update.c` is read by other versions, at a fixed place in
  the image: don't change its fields, only add at the end.
- The bootloader must stay under 24 KB (it has about 900 bytes left).
- The project was first called cyberdeck. That name stays where Tab5s and servers
  already use it: the settings group (`MY_SETTINGS`), the update header
  `tab5-cyberdeck-update`, the folder and command on the update server, the
  signing key's file name.
- `components/libvterm` is Neovim's; our changes there are marked `HARDENED`.
- `components/mldsa/mldsa` is mldsa-native's and stays unchanged; our settings and
  the one function to call are next to it (its README says how to update).
- Don't update the ESP32-C6's firmware: there is no way back if it fails.
- Everything from a server is untrusted: text goes through `harmless()` or the
  terminal, sizes are checked.
- C style: see `.clang-format`. Comments say why, in plain words.
- This repository is meant for the public: no addresses, network names, keys or passwords in
  it, also not in examples and commit messages.
