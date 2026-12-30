# Design: a second, post-quantum signature on updates

Status: the choices are made (2026-12-28, see the end). The library,
publishing and the check in the firmware are built (steps 2 to 4 of the
rollout). Where the code differs from the plan below, see
[As built](#as-built).

It answers code scanning alert #14 (CWE-327): `manifest_read()` in
`main/manifest.c` checked updates with Ed25519 only. The text below was written
before the change, so "today" means before it.

## What it is for

An update is trusted because its manifest carries an Ed25519 signature
([updates.md](updates.md)). A large quantum computer could work out the private
key from the public key, which is in every image, and then sign any firmware.
No such computer exists today. But the fix has to be on every Tab5 before one
does, and it can only get there through an update that is still trusted. So it
is done early.

The change: an update needs **two** signatures, Ed25519 as now and ML-DSA
(FIPS 204, built on lattices, which quantum computers are not known to break).
Both must be valid. Whoever breaks one of them still can't install anything.
That also covers the opposite risk: ML-DSA and its code are young, and if one of
them turns out weak, Ed25519 still holds.

What it does **not** do:

- A Tab5 that still runs a version from before this change checks Ed25519 only.
  It is protected once it has installed a version with the new check.
- `update back`, and the bootloader's going back after a failed trial, can
  return to such an older version while one is still in the other slot.
- Both private keys are on the same computer. Whoever steals them and the
  passphrase can sign.
- SSH host keys, the Tab5's login key and WireGuard's key agreement stay as they
  are. For updates that is no loss: the server was never trusted
  ([threat-model.md](threat-model.md), 5.3). It can withhold an update or send a
  new version back, as today.
- Flashing over USB, and the signatures on releases (tags, build attestations),
  are not touched. The bootloader is not touched either: it checks no
  signature today, and it has 976 bytes left of its 24 KB.

## What installed Tab5s accept today

Checked against `main/manifest.c` and `main/update.c`:

- A manifest over 1024 bytes is refused (`MANIFEST_MAX`, `take_manifest()`).
- Nothing may follow the `sig` line, nothing may stand between `note` and
  `sig`, and the first line must be `tab5-cyberdeck-update 1`.
- They ask the server for exactly two things, `manifest` and `image`.

So the manifest they read can't change by a single byte, and an ML-DSA
signature (2,420 to 4,627 bytes) can't be put into it. The new signature goes
into a **new file that old versions never ask for**. No bridge release is
needed.

## The format

The server gets a third file, `manifest2`:

```text
manifest2 = the file `manifest`, byte for byte  +  the ML-DSA signature, raw
```

- `manifest` stays exactly as it is, with its Ed25519 `sig` line, and is still
  published every time. Old versions use it. That never stops: a Tab5 that
  skipped a year of releases must still find it.
- New versions fetch `manifest2` and `image`, never `manifest` (except in the
  trial, below). One fetch, so the pair can't be half old and half new, and
  `update` logs in no more often than today.
- The split is by length only. With ML-DSA-65 the signature is the last 3,309
  bytes; the rest, 1 to 1024 bytes, is the manifest. Any other length is
  refused. Nothing is parsed before both signatures have been checked.
- **What ML-DSA signs:** the whole manifest part, every byte up to the
  signature, the Ed25519 `sig` line included. So it also fixes which Ed25519
  signature belongs to it. Plain ML-DSA (FIPS 204, algorithm 3, not the
  pre-hashed kind), with the context string `telpher-update-pq-1`, so that a
  signature made for anything else never counts here.
- **What Ed25519 signs:** as today, everything before its `sig` line.
- The fetch commands follow the two that exist: `cyberdeck-update manifest2`,
  or else `cat cyberdeck/manifest2`.

Tried on a PC, for ML-DSA-44 and ML-DSA-65: OpenSSL 3.5.5 made the key (also
encrypted with a passphrase) and a signature with a context string
(`openssl pkeyutl -sign -pkeyopt context-string:...`); mldsa-native v2.1.0
accepted it, and refused it with another context or one bit changed.

## The check

`manifest_read()` gets the ML-DSA signature and key as well. It answers yes only
if the length is right, Ed25519 is valid **and** ML-DSA is valid. Both are always
checked. Only then are the fields read, as today. `manifest.c` stays free of
ESP-IDF, so the PC tests keep testing the very code the Tab5 runs.

**No way around it.** A version built with the ML-DSA key demands both
signatures. That is fixed when it is built. No setting, no field in the
manifest and no answer from the server can switch it off. If `manifest2` is
missing, short, or only its Ed25519 half is good, the answer is no; the old
`manifest` is never accepted in its place. Someone who can forge Ed25519 and
leaves the second signature out gets nowhere. Only a strictly newer version is
installed, as today, so an old genuine pair can't be played back.

What is left is going back to a version from before the change:

- `update back` already needs the passphrase. It will warn when the version
  before checks only one signature, as it does today for the preshared key.
- A trial that fails goes back by itself. The server can cause that. For the
  first version with the new check, it puts the Tab5 where it was before: no
  worse, but not yet better. So the change counts as arrived when that version
  is kept, and as complete when the other slot holds one too. A second
  release right after the first does that.

## Moving over

No Tab5 has to be touched, and the order of versions doesn't matter:

| The Tab5 runs | It fetches | It checks |
|---|---|---|
| any version from before the change | `manifest`, `image` | Ed25519 |
| a version with the new check | `manifest2`, `image` | Ed25519 and ML-DSA |

An old version installs the newest one directly, however many it skipped.

The new version must not be kept if it can't fetch its own updates. The trial
already tries the update path; it now fetches `manifest2` and checks both
signatures. When the new version starts, the server holds that version's own
`manifest2`, so the trial proves the real key against a real signature. A wrong
key in the build, a verifier that fails, or a crash in it all end the same way:
the Tab5 goes back to the version before, which still updates.

One gap needs a rule. A server where the Tab5's key may run only one command
([updates.md](updates.md)) needs a new case for `cyberdeck-update manifest2`.
Without it the fetch fails, and by today's rule (`trial_rule.h`: "no files
there" proves nothing) the version would be kept, unable to update until the
server is fixed. Proposed: when `manifest2` can't be had, the trial asks for
`manifest`. If that comes and its Ed25519 signature is right, this is the right
server and it lacks the new file: the version goes back, and says why. This
gives the server no new power; it can already send a version back.

## Keys

- **Making it.** `tools/publish.py --key` makes both keys from then on. For a
  setup that has the Ed25519 key, `tools/publish.py --key-pq` adds the second:
  `openssl genpkey -algorithm ML-DSA-65`, encrypted with a passphrase like the
  first. It needs OpenSSL 3.5 or later (the docs say 3 today).
- **Where.** `~/.config/tab5/cyberdeck-signing-pq.pem`, next to the first, and
  its public half as `cyberdeck-signing-pq.pub`. Back it up with the first one.
  Losing either means USB.
- **In the build.** `main/update_key_pq.h`, written by the script and ignored
  by git like `update_key.h`: 1,952 bytes for ML-DSA-65. `main/CMakeLists.txt`
  finds it the same way and sets `TELPHER_UPDATE_KEY_PQ`.
- **Builds without a key.**

  | `update_key.h` | `update_key_pq.h` | The build |
  |---|---|---|
  | no | no | works; updates are off, as today (CI, releases) |
  | yes | yes | works; both signatures are demanded |
  | only one of them | | stops, and names the command that makes the other |

  A build that quietly checked Ed25519 only would undo the change the next time
  it is installed. A build that quietly had updates off would need USB to
  repair.
- **Publishing.** `publish.py` refuses unless both headers match both keys, as
  it does for one today. It asks for the passphrase once, after the build,
  signs with Ed25519, then signs the result with ML-DSA, checks both signatures
  itself, and uploads `image`, `manifest2` and `manifest`.

## ML-DSA-44, 65 or 87

Sizes are FIPS 204's, as listed in mldsa-native's `META.yml`. Stack is the sum
of the largest frames on the way down, from `-fstack-usage` with the firmware's
compiler and flags (mldsa-native v2.1.0, C code only, default memory setting).
It is not measured on the board.

| | ML-DSA-44 | ML-DSA-65 | ML-DSA-87 |
|---|---|---|---|
| NIST category | 2 | 3 | 5 |
| Public key (in flash) | 1,312 | 1,952 | 2,592 |
| Signature (downloaded) | 2,420 | 3,309 | 4,627 |
| Stack to verify | about 30 KB | about 46 KB | about 75 KB |
| Code (verify only) | 12.2 KB | 12.6 KB | not built |

Ed25519 is at about the level of category 1 to 2, so ML-DSA-44 matches it.
ML-DSA-65 costs 900 bytes more per update and 16 KB more stack for a moment,
and leaves a margin if attacks on lattices get better. Changing the parameter
set later means a new key and this whole move again. ML-DSA-87 doesn't fit the
shell task's stack without the low-memory setting.

Not chosen: SLH-DSA (FIPS 205) rests on hash functions only, but its smallest
signature is about 7.9 KB, and it would need a second new library. LMS and XMSS
are small and well trusted, but the signer must never use a state twice; a key
file restored from a backup would do exactly that.

## The verifier

Looked up in the ESP-IDF v6.1.1 source and in each project's repository on
2026-12-28.

| Candidate | Licence | State | Fit |
|---|---|---|---|
| ESP-IDF 6.1.1's Mbed TLS 4.1.1 / TF-PSA-Crypto 1.1.1 | Apache-2.0 or GPL-2.0-or-later | Brings a copy of mldsa-native, switched off (`TF_PSA_CRYPTO_PQCP_MLDSA_ENABLED`, "experimental", in `crypto_config.h`). Its wrapper builds ML-DSA-87 only. No PSA function reaches it, and ESP-IDF has no Kconfig option for it. TF-PSA-Crypto 1.3.0's notes still say "not yet exposed to applications" | no |
| That copy, built from ESP-IDF's folder by our own component | Apache-2.0, ISC or MIT | An older fork: verify takes 39 KB (44) or 62 KB (65) of stack. A private path that any ESP-IDF update may move | possible, not advised |
| **mldsa-native v2.1.0**, copied into `components/` | Apache-2.0, ISC or MIT | v2.0.0 (August 2026) was the first stable release, v2.1.0 is from November 2026. Plain C90. Its C code is proved free of out-of-bounds access and overflow with CBMC; tested against NIST's ACVP vectors and Wycheproof. It is what TF-PSA-Crypto and liboqs build on | **yes** |
| libsodium, libssh (already in the build) | | No ML-DSA in the versions we use | no |
| PQClean | | Archived | no |
| pq-crystals/dilithium (the reference code) | | mldsa-native is derived from it and adds the proofs and tests | no |
| wolfSSL | GPL-3.0 | A whole TLS library, and the licence would bind the firmware | no |
| Not on Espressif's component registry | | A search for "mldsa" finds only wolfSSL and an ML-KEM component | |

Proposed: copy `mldsa/` of mldsa-native v2.1.0 into `components/mldsa`, without
its assembly backends (about 14,000 lines of C), unchanged, with our settings
in one header: one parameter set, no key generation, no signing
(`MLD_CONFIG_NO_KEYPAIR_API`, `MLD_CONFIG_NO_SIGN_API`,
`MLD_CONFIG_NO_RANDOMIZED_API`), its own SHA-3 code. Taken under MIT, with the
commit in a README as for libvterm, and entries in `REUSE.toml`,
`THIRD_PARTY_NOTICES.md` and the SBOM. A verifier handles no secrets, so timing
side channels don't matter here.

### Cost

| | | Source |
|---|---|---|
| Flash | about 13 KB of code, plus the key: under 15 KB. The image is 3,002,544 bytes in a slot of 5,177,344, so 42 % is free | measured in a firmware build that calls it |
| Internal RAM | 3.3 KB: the buffer for the manifest grows from 1,024 to 4,333 bytes. No heap | from the sizes |
| Stack | about 46 KB for ML-DSA-65, for the length of the check | compiler's frame sizes; not measured on the board |
| Time | 90 microseconds on a PC for ML-DSA-65. On the Tab5 a guess: some milliseconds to some tens | PC measured; Tab5 not |
| Download | 3.3 KB more, next to about 3 MB | |

### Where the stack is

On the shell task, which runs `update` and the trial's check. It has 80 KB,
made for the SSH key exchange, which takes about 50 KB at its deepest
([debugging.md](debugging.md) shows 30,060 bytes never used after a session).
The signature check runs after `ssh_fetch()` has returned, near the bottom of
that stack, so the two don't add up: about 46 KB of roughly 75 KB that are free
then. No new task and no memory from the heap.

This has to be confirmed on the board before the firmware change merges: the
log line "Stack never used" after an `update`, and the time. If it is too
close, mldsa-native's low-memory setting (`MLD_CONFIG_REDUCE_RAM`) brings the
frames down to about 12 KB at the cost of speed. An overflow would not be
silent: the stack guard stops the chip, and during a trial that means going
back.

## What the user sees

- `update`, when either signature or the length is wrong:
  `The update is not signed with the right keys. Not installing it.` The log
  over USB says which check failed.
- `update`, when there is no `manifest2`: `No update information from <host>.`
  and a line that this version needs `manifest2`: publish with the current
  `tools/publish.py`, and see updates.md if the Tab5's key may run only one
  command.
- The trial, when the server has `manifest` but not `manifest2`:
  `It can't: the server has no manifest2. Going back to the version before, restarting...`
- `update back`, when the version before checks one signature only: a warning
  before the question.
- `info` says which signatures updates need.
- A build with one key header of two: an error from CMake with the command to
  run.

## Tests

- **Known answers.** The Wycheproof file for the chosen parameter set
  (`mldsa_65_verify_test.json`, Apache-2.0) runs against our build of the
  library on the PC, with ASan and UBSan, in `test/update.sh` or a script of
  its own. mldsa-native's own project runs NIST's ACVP vectors on every change;
  we run them once when the copy is made and again whenever it is updated.
- **`test/update.sh`.** As today, `publish.py`'s own code signs with throw-away
  keys and `manifest.c` reads the result. New cases, all refused: the old
  `manifest` alone; the signature part one byte short or long; one bit changed
  in each part; a good Ed25519 with a wrong ML-DSA and the reverse; the ML-DSA
  signature of another manifest; another key; another context string.
- **`test/update_unit.c`.** `update.c` with both keys and with none; the build
  refuses one of two. The trial: `manifest2` missing while `manifest` is
  genuine goes back; nothing there at all proves nothing; a wrong signature
  goes back.
- **Fuzzing.** The `manifest` libFuzzer target takes the new format, with a
  genuine pair as seed and a longer `max_len`. A new target feeds changed
  signatures straight to the verifier with a fixed key and message: nothing but
  the genuine one may pass, and the sanitizers watch the decoding.
- **On the board.** Stack and time, as above. A real update from a version
  before the change, and one from a version after it. A server without the new
  case: the trial must go back. `update back` and its warning.

## Rollout

1. The owner makes the choices below. Done.
2. **The library**: `components/mldsa`, its tests and vectors, licence entries.
   The app doesn't use it yet. Done.
3. **Publishing**: `publish.py` makes the second key and uploads `manifest2`
   next to `manifest`. Old versions don't notice. updates.md gets the new case
   for the forced command. The owner makes the key, adds the case on the
   server, and publishes once as usual.
4. **The check**: `manifest.c`, `update.c`, the build rule, the tests, and the
   stack measured on the board. From this version on both signatures are
   demanded.
5. Publish it. The Tab5 installs it through the old `manifest`; the trial
   proves `manifest2`. Publish once more, so that both slots check both.
6. The documents: `SECURITY.md`, `docs/updates.md`, `docs/threat-model.md`
   (5.3, B6, the CWE-327 row), `docs/security.md`, `docs/how-it-works.md`,
   `docs/getting-started.md`, `CLAUDE.md` (the second key header),
   `CHANGELOG.md`.

Step 3 before step 4 matters: a version with the check finds its `manifest2`
only if the server already has it.

## As built

- **An empty answer counts as "no such file".** The `case` for the Tab5's key
  that [updates.md](updates.md) shows says nothing, and ends well, when it is
  asked for a name it doesn't know. So the trial and `update` then say that
  `manifest2` is missing, not that a signature is wrong.
- **`update back` asks the other version itself.** Each image has a small record
  behind its app description, where ESP-IDF leaves room for one: how many
  signatures it wants on an update (`app_notes` in `update.c`). A version from
  before the change has none. A date to compare with, as for the preshared key,
  would have had to be guessed before the change was merged.
- **`info`** has a line of its own for it, `updates`.
- **Stack and time, measured on the board** on 2026-12-29 (in the shell task,
  at start-up, with a manifest2 of the test's own keys): both checks together
  take 21 to 22 ms, 7 ms of that for Ed25519, and 47 KB of stack. 34 KB of the
  task's 80 were never used; an SSH session leaves 30. So the library keeps its
  default memory setting, and ML-DSA-65 stays.
- **The way over, on the board** on 2026-12-30, from a version before the change
  and with a server that had `manifest` and `image` only: it installed, looked
  for `manifest2` three times in 40 seconds, said why, and went back by itself.
  With `manifest2` there, the same update installed again, found it genuine and
  was kept. `update back` then warned that the version before checks one
  signature.
- **The verifier's fuzz target** is `mldsa`, from step 2. The `manifest` target
  signs with both keys; its library is built without the sanitizers, or
  signing would leave about one in fifteen of the inputs.

## Not verified

- On the board: an update from a version that checks both signatures to the next
  one. That needs a second version; so far it is tested on the PC only.
- Which OpenSSL version first had ML-DSA. 3.5.5 has it.
- The NSA advisory the alert names. From memory, not looked up: CNSA 2.0 names
  ML-DSA-87, and LMS or XMSS for firmware. This design follows neither to the
  letter.
- SLH-DSA's sizes are quoted from FIPS 205 from memory.

## Decisions

Made by the owner on 2026-12-28:

1. **Parameter set: ML-DSA-65.** It costs 900 bytes and an estimated 16 KB of
   stack more than ML-DSA-44, and it can't be changed later without a new key
   and a second move. ML-DSA-44 is the fallback if the board shows that the
   stack is too close.
2. **Verifier: mldsa-native v2.1.0, copied into `components/mldsa`.** ESP-IDF's
   own copy can't be used yet and takes more stack. Once ESP-IDF offers ML-DSA
   to apps, our copy can go.
3. **One new file, `manifest2`,** with the manifest and the ML-DSA signature. A
   separate signature file would mean one more login per `update` and a moment
   on the server when the two don't belong together.
4. **The trial, when the server has `manifest` but no `manifest2`: go back.**
   Otherwise a version is kept that can't update until someone fixes the
   server.
5. **One passphrase for both keys, asked once.** Two would be typed in the same
   place at the same moment, and guard next to nothing more.

Taken over from the proposal, not asked separately:

6. **A build with only one of the two key headers stops with a message.** The
   other choices fail quietly: Ed25519 only undoes the change, updates off needs
   USB.
7. **A second release right after the first, and a warning in `update back`.**
   Until both slots hold a version with the check, one step back is Ed25519 only
   again.
8. **Stack and time are measured on the board before the check merges.** The
   result decides between the library's default and its low-memory setting, and
   may reopen decision 1.
