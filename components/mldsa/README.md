# mldsa

Checks ML-DSA-65 signatures (FIPS 204), which quantum computers are not known to
be able to forge. It is for the second signature on updates
([design-update-pq.md](../../docs/design-update-pq.md)); nothing in `main/` uses it yet.

`mldsa/` is a copy of the C code of
<https://github.com/pq-code-package/mldsa-native>, version 2.1.0 (commit
`c9999d77599a9f0f0281ad745ad59a83f177b22c`), **unchanged**. Its files may be used
under Apache-2.0, ISC or MIT; we take MIT (`LICENSE` is theirs and has all three).

Ours are:

- `include/mldsa_verify.h`, `mldsa_verify.c`: the one function to call,
  `mldsa65_verify()`. It checks the lengths, which the library leaves to its
  caller, and answers yes or no.
- `mldsa_native_config.h`: the settings. ML-DSA-65 only; no key generation, no
  signing, no random numbers; the library's own SHA-3; no assembly.
- `CMakeLists.txt`, `sbom.yml`.

## Left out

From upstream's `mldsa/`: the assembly backends (`src/native/`,
`src/fips202/native/`, `mldsa_native_asm.S`), the file that includes all others
(`mldsa_native.c`), its settings file (ours takes its place and name) and its
README. From the rest of the project: tests, proofs, examples, scripts.

## Cost

Measured with ESP-IDF v6.1.1 and the firmware's own flags (`-O2`), not on the board.
The stack is the deepest path from `mldsa65_verify()` down, added up from the
compiler's frame sizes (`-fstack-usage`), without `memcpy()` and interrupts.

| | Flash | Stack |
|---|---|---|
| as it is | 12,608 bytes | 45,760 bytes |
| with `MLD_CONFIG_REDUCE_RAM`, which is slower | 11,230 bytes | 12,608 bytes |

No heap, no static RAM.

## Tests

`test/mldsa.sh` builds these files on the PC with AddressSanitizer and UBSan, in
both memory settings, and runs our own cases and Wycheproof's vectors.
`test/mldsa.sh acvp` runs NIST's instead. `test/fuzz.sh mldsa` fuzzes the check.

## Updating

1. Get the new version from the project's GitHub repository, and compare the
   commit its tag points to with the one you name here.
2. Replace `mldsa/mldsa_native.h`, `mldsa/src/*.[ch]`, `mldsa/src/zetas.inc`,
   `mldsa/src/fips202/*.[ch]` and `LICENSE`. New C files go into
   `CMakeLists.txt`.
3. Read what changed in upstream's `mldsa_native_config.h`: a new option may
   need a line in ours.
4. Change version and commit here, in `sbom.yml` and in `THIRD_PARTY_NOTICES.md`.
5. Run `test/mldsa.sh`, `test/mldsa.sh acvp` and `test/fuzz.sh mldsa`, and
   measure the stack again.
