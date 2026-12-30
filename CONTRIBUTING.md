# Contributing

Thank you for wanting to help. This is a small project with one maintainer, so
please be patient with answers. Everyone taking part follows the
[Code of Conduct](CODE_OF_CONDUCT.md).

You don't need to write code to help: a report that says "it worked (or not) on
my Tab5, with this hardware" is useful, and so is a fix for a sentence in the
docs that confused you.

## Before you start

- **Bug or idea?** Open an issue first (the forms ask for what is needed). For
  anything bigger than a small fix, agree on the idea in an issue before you
  spend time on it.
- **A vulnerability?** Don't open an issue. Follow [SECURITY.md](SECURITY.md).
- **A question about using it?** [docs/using.md](docs/using.md) and
  [docs/troubleshooting.md](docs/troubleshooting.md) first, then an issue.

## Build and test

- Building and flashing: [docs/getting-started.md](docs/getting-started.md).
  [docs/how-it-works.md](docs/how-it-works.md) says which file does what.
- Tests, which run on a Linux computer without the board: the
  [Tests section of the README](README.md#tests) lists them and what they need.
  Run `test/run.sh` and `test/run.sh fuzz` always; `test/update.sh` and
  `test/vault.sh` after a firmware build; `test/ssh.sh` when you changed
  `main/ssh.c`, `main/vault.c` or `main/term.c`; and `test/mldsa.sh` when you
  changed `components/mldsa`.
- `tools/coverage.sh` runs those PC tests with coverage and shows, per file, which
  lines of `main/` no test reaches. CI shows the same in the `coverage` job's
  summary. It fails when fewer than 98% of the lines or 80% of the branches run;
  the `coverage` job is not part of the required check `ok`, so a drop is a red
  cross to fix, not a block. **Policy:** a change that adds major new functionality must add tests for it
  to the automated test suite (the ones above); a bug fix should add a test that
  fails without the fix. If the code can only be tried on the board, say so in the
  pull request.
- `test/fuzz.sh` fuzzes the code that reads what a server or a network sends
  (the terminal, the update manifest, ML-DSA signatures, the network time, the status bar), and
  what is read back from flash, which whoever holds the Tab5 can change (the
  vault, the tunnel's settings, known and pinned server keys, the clock chip), with
  libFuzzer, one minute per target, all at the same time. libFuzzer watches
  which code each input reaches and builds on the ones that reach new code, so
  it gets further than random bytes. It needs clang with libFuzzer (on Debian
  or Ubuntu `clang` and `libclang-rt-dev`), libsodium and libssh. A failing input is
  saved as `crash-…`; `test/fuzz.sh TARGET FILE` repeats it. Each file in
  `test/libfuzzer/` says at the top what its input means. A bug found but not
  fixed yet goes into `test/libfuzzer/known-bugs.supp`, so that the fuzzers can
  look for others. Run it before a push when you changed one of those parts.
- `tools/ci-local.sh` runs the jobs of the CI workflow in podman, the way GitHub
  does (it needs podman and a few container images; the top of the script says
  which). Use it when "it works here" and CI disagrees.
- Changes to the firmware that you could not try on a real Tab5 are fine, but say
  so in the pull request.

## Checks before a commit: pre-commit

The checks are in `.pre-commit-config.yaml`. Install them once per clone:

```bash
uvx pre-commit install          # needs uv: https://docs.astral.sh/uv/
uvx pre-commit run --all-files  # everything, without committing
```

- **On every commit:** secrets (gitleaks), GitHub workflows (actionlint,
  zizmor), shell (shellcheck), Python (ruff), licence data (reuse), C
  (cppcheck, and clang-format on the lines you changed), a refusal of key files, the private-words check (below), and,
  depending on which files changed, the fast unit tests and the site check.
- **On every push** (slow, and only when the files they cover changed): the
  fuzz tests (`test/run.sh fuzz` and `test/fuzz.sh`), `test/update.sh`,
  `test/vault.sh`, `test/mldsa.sh` and `test/ssh.sh`.
  `test/ssh.sh` runs a real `sshd` on your computer, so it needs `openssh-server`,
  `libssh-dev`, `libsodium-dev`, `openssl` (3.5 or later) and `tmux`, and a firmware build
  before it (that build downloads libsodium's sources).
- **Private words:** if you keep a list of words that must not appear in
  anything you publish (your own host or network names, say) in
  `~/.config/tab5/private-words`, a hook refuses commits and commit messages that
  contain one. Without the list, the hook does nothing.

CI runs the same kinds of checks, so a pull request that skipped the hooks is
caught there, only later. CI's `format` job runs clang-format 18 on all the lines
your pull request changes; the hook brings the same version along (18.1.8, pinned in
`tools/format-requirements.txt` for CI), so the two agree.
`git clang-format --staged` fixes the staged lines for you.

## Style

- C: the style is in `.clang-format` (4 spaces, 100 columns, function braces on
  their own line). **Only the lines you changed are checked**, and nobody
  reformats the rest of a file: don't mix a reformat into a change. Your editor can use
  `.editorconfig` and `.clang-format` as they are.
- **Comments say why**, in plain words, not what the next line does. Name the
  trap, the limit or the surprise.
- **Everything from a server is untrusted.** Text goes through `harmless()` or
  the terminal, and sizes are checked before use.
- No addresses, network names, keys or passwords anywhere in the repository,
  not in examples or commit messages either: use names such as `pc.local`
  and the documentation address ranges.
- `components/libvterm` is Neovim's copy; our changes there are marked `HARDENED`
  or described in its README. `components/mldsa/mldsa` is mldsa-native's and stays
  unchanged.

## Two things never to do

1. **Never commit `main/update_key.h`, `main/update_key_pq.h`, or any key** (`*.pem`, `*.key`, SSH keys).
   The file is ignored by git, and a hook refuses it. If a key was ever committed
   or pushed, treat it as lost, and tell the maintainer through
   [SECURITY.md](SECURITY.md).
2. **Never update the firmware of the ESP32-C6** (the Wi-Fi chip on the Tab5).
   If it fails there is no way back. Code that does it will not be accepted.

## Commits and sign-off

Short commit subjects in the imperative, like the existing ones (`SSH: pin a
server's key`), and a body that says why. Every commit needs a sign-off, which
`git commit -s` adds:

```text
Signed-off-by: Your Name <your e-mail>
```

The name and address come from your git configuration (`user.name`,
`user.email`). If you don't want your e-mail address in a public repository, GitHub's
no-reply address works: the sign-off is only about the name you use. By adding the
line, you state the [Developer Certificate of Origin 1.1](https://developercertificate.org/):

> Developer Certificate of Origin
> Version 1.1
>
> Copyright (C) 2004, 2006 The Linux Foundation and its contributors.
>
> Everyone is permitted to copy and distribute verbatim copies of this
> license document, but changing it is not allowed.
>
> Developer's Certificate of Origin 1.1
>
> By making a contribution to this project, I certify that:
>
> (a) The contribution was created in whole or in part by me and I
> have the right to submit it under the open source license
> indicated in the file; or
>
> (b) The contribution is based upon previous work that, to the best
> of my knowledge, is covered under an appropriate open source
> license and I have the right under that license to submit that
> work with modifications, whether created in whole or in part
> by me, under the same open source license (unless I am
> permitted to submit under a different license), as indicated
> in the file; or
>
> (c) The contribution was provided directly to me by some other
> person who certified (a), (b) or (c) and I have not modified
> it.
>
> (d) I understand and agree that this project and the contribution
> are public and that a record of the contribution (including all
> personal information I submit with it, including my sign-off) is
> maintained indefinitely and may be redistributed consistent with
> this project or the open source license(s) involved.

In plain words: you wrote it or have the right to pass it on, and you accept that
it comes under this project's [MIT licence](LICENSE). There is no other
agreement to sign. Forgot it? `git commit --amend -s` for the last commit, or
`git rebase --signoff main` for several.

The `dco` job of CI checks every commit of a pull request for a line that matches
its author's name and address (Dependabot's commits are exempt). Like the `format`
job, it is not a required check: only `ok` is. The maintainer still won't merge
a pull request without sign-offs.

## Pull requests

- Small and about one thing. Fill in the template: what and why, which tests you
  ran, whether you tried it on a board.
- CI must be green: the required check is called **ok**, and it passes when all
  the jobs behind it pass.
- Pull requests are merged by **squashing** into one commit, so the history stays
  short. The title of your pull request becomes the commit subject: write it
  like one.
- Changes users will notice get a line under "Unreleased" in
  [CHANGELOG.md](CHANGELOG.md).
- A change to what crosses a trust boundary updates
  [docs/threat-model.md](docs/threat-model.md) in the same pull request: new data
  from a server or the network, a new port or protocol, a new setting or command
  that decides whom the Tab5 trusts, changes to the vault, updates, the clock rule,
  USB input or the lock screen, a new component, new workflow permissions.

## Review

Every change reaches `main` through a pull request; nobody can push to it
directly, the maintainer included. The maintainer reads each pull request
before merging it and checks:

- **Is it right?** It does what the description says, and its tests would fail
  without it. A fixed bug gets a test that shows the bug.
- **Is it safe?** Everything from a server, the network or USB is untrusted:
  text reaches the screen through `harmless()` or the terminal, sizes are checked
  before copying, and a refusal says why in plain words. Nothing a server sends
  can start something only the user may start. Keys never leave the vault in
  plain text.
- **Is the threat model still true?** See the last point under
  [Pull requests](#pull-requests).
- **Nothing private:** no addresses, network names, keys or passwords, also not
  in examples, tests or commit messages.
- **Can the next person follow it?** Comments say why, in plain words; names say
  what things are; the change keeps to one thing.
- **Docs and changelog** follow the change: README for what users do,
  [docs/how-it-works.md](docs/how-it-works.md) for which file does what.
- **On the board:** for a change to drivers, the screen, the keyboard, Wi-Fi or
  updates, the pull request says whether it was tried on a Tab5.

A pull request is merged when CI is green, these points hold, and the questions
in the review are answered. There is one maintainer, so their own changes have
no second reviewer: CI, CodeQL and the checks above stand in.

Maintainers: [docs/releasing.md](docs/releasing.md) says how a release is made.
