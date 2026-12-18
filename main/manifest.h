/*
 * What describes an update, and the proof that it is genuine.
 * No ESP-IDF in here, so test/update.sh checks this file on the PC.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MANIFEST_MAX 1024
#define VERSION_LEN  15 // "20261218.204512": when it was built, UTC

typedef struct {
    char version[VERSION_LEN + 1];
    uint32_t size;
    uint8_t sha256[32];
    char note[81];
} manifest_t;

// False if a single byte is not as it was signed, or anything is missing.
bool manifest_read(const char *text, size_t len, const uint8_t public_key[32], manifest_t *out);
bool version_valid(const char *version);
bool version_newer(const char *version, const char *than);
