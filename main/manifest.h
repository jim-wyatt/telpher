/*
 * What describes an update, and the proof that it is genuine.
 * No ESP-IDF in here, so test/update.sh checks this file on the PC.
 *
 * tools/publish.py writes and signs the manifest, manifest.c reads it (its
 * header shows one), and update.c decides what to do with it. See
 * docs/updates.md.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mldsa_verify.h"

#define MANIFEST_MAX 1024 // bytes: anything longer is not a manifest
// The file `manifest2`: the file `manifest`, byte for byte, and then the
// ML-DSA-65 signature of all of it, raw.
#define MANIFEST2_MAX (MANIFEST_MAX + MLDSA65_SIG_LEN)
// What that signature is for (tools/publish.py's PQ_CONTEXT): one made with the
// same key for anything else doesn't count.
#define MANIFEST2_CONTEXT "telpher-update-pq-1"
#define VERSION_LEN  15 // "20261218.204512": when it was built, UTC

typedef struct {
    char version[VERSION_LEN + 1];
    uint32_t size;      // of the image, in bytes
    uint8_t sha256[32]; // the image's SHA-256 hash: any change to it changes this
    char note[81];      // what is new, printable ASCII only
} manifest_t;

// Reads the file `manifest2`, len bytes. Checks both signatures first, Ed25519
// with public_key and ML-DSA-65 with public_key_pq, and only if both are right
// reads the fields into out. False if a single byte is not as it was signed, or
// anything is missing. *why then says in a few words what was wrong, for the
// log; it is NULL when all is well.
// Takes about 48 KB of stack (mldsa_verify.h).
bool manifest_read(const void *data, size_t len, const uint8_t public_key[32],
                   const uint8_t public_key_pq[MLDSA65_KEY_LEN], manifest_t *out, const char **why);
// Is this a genuine `manifest`, the file for versions that check Ed25519 only?
// Says that the server is the right one. Never a reason to install anything.
bool manifest_old_genuine(const char *text, size_t len, const uint8_t public_key[32]);
bool version_valid(const char *version); // "YYYYMMDD.HHMMSS": 8 digits, '.', 6 digits
// True if version is valid and later than than (or than is not a valid one).
bool version_newer(const char *version, const char *than);
