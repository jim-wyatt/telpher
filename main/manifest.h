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

#define MANIFEST_MAX 1024 // bytes: anything longer is not a manifest
#define VERSION_LEN  15 // "20261218.204512": when it was built, UTC

typedef struct {
    char version[VERSION_LEN + 1];
    uint32_t size;      // of the image, in bytes
    uint8_t sha256[32]; // the image's SHA-256 hash: any change to it changes this
    char note[81];      // what is new, printable ASCII only
} manifest_t;

// Checks the Ed25519 signature with public_key first, and only then reads the
// fields into out. text is len bytes; a '\0' in it is refused.
// False if a single byte is not as it was signed, or anything is missing.
bool manifest_read(const char *text, size_t len, const uint8_t public_key[32], manifest_t *out);
bool version_valid(const char *version); // "YYYYMMDD.HHMMSS": 8 digits, '.', 6 digits
// True if version is valid and later than than (or than is not a valid one).
bool version_newer(const char *version, const char *than);
