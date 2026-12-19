/*
 * libFuzzer target: an update's manifest (main/manifest.c), as a hostile
 * server or network could send it. Built and run by test/fuzz.sh.
 *
 * The first byte says what the rest is:
 *   even  the manifest as it arrives. A fuzzer can't forge a signature, so
 *         this reaches the part before the signature check: finding the
 *         "sig" line, base64, and the check itself.
 *   odd   the lines above "sig". This file signs them with its own throw-away
 *         key and adds the "sig" line, so the fields after the check are read
 *         too: what a server could send if the owner's key were stolen, or
 *         what tools/publish.py could get wrong.
 */
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "manifest.h"

static uint8_t s_pk[crypto_sign_PUBLICKEYBYTES], s_sk[crypto_sign_SECRETKEYBYTES];

int LLVMFuzzerInitialize(int *argc, char ***argv)
{
    // The same key every time, so that a crash can be repeated from its input
    static const uint8_t SEED[crypto_sign_SEEDBYTES] = {'t', 'e', 's', 't', ' ', 'o', 'n', 'l', 'y'};
    if (sodium_init() < 0 || crypto_sign_seed_keypair(s_pk, s_sk, SEED) != 0) exit(2);
    return 0;
}

static bool printable(const char *s, size_t cap)
{
    const char *nul = memchr(s, '\0', cap);
    if (!nul) return false;
    for (; s < nul; s++) if (*s < 0x20 || *s > 0x7e) return false;
    return true;
}

// The rules of version_newer(): alphabetical order of valid versions, and a valid one is newer than anything else.
static void versions(const char *a, const char *b)
{
    const bool na = version_newer(a, b), nb = version_newer(b, a);
    if (version_newer(a, a)) __builtin_trap();
    if (na && !version_valid(a)) __builtin_trap();
    if (version_valid(a) && version_valid(b) && strcmp(a, b) && na == nb) __builtin_trap();
    if (version_valid(a) && !version_valid(b) && !na) __builtin_trap();
}

static void check(const char *text, size_t len, bool forged)
{
    char *copy = malloc(len ? len : 1); // a block of its own, so that reading past its end is noticed
    memcpy(copy, text, len);
    manifest_t m;
    const bool ok = manifest_read(copy, len, s_pk, &m);
    free(copy);
    if (!ok) return;
    if (forged) __builtin_trap(); // only the right key's signature counts
    // What update.c relies on once a manifest was accepted
    if (!version_valid(m.version) || m.size < 1 || m.size > 16 * 1024 * 1024) __builtin_trap();
    if (!printable(m.version, sizeof(m.version)) || !printable(m.note, sizeof(m.note))) __builtin_trap();
    char other[VERSION_LEN + 1] = "";
    snprintf(other, sizeof(other), "%s", m.note);
    versions(m.version, other);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1) return 0;
    const char *body = (const char *)data + 1;
    size_t n = size - 1;
    if (!(data[0] & 1)) {
        // Some seeds are manifests signed with this file's key. Each change the
        // fuzzer makes to one should get it refused (test/update.sh checks
        // that more strictly, bit by bit).
        check(body, n, false);
        char a[VERSION_LEN + 1] = "", b[VERSION_LEN + 1] = "";
        if (n >= 2 * VERSION_LEN) {
            memcpy(a, body, VERSION_LEN);
            memcpy(b, body + VERSION_LEN, VERSION_LEN);
        }
        versions(a, b);
        return 0;
    }
    if (n > MANIFEST_MAX) return 0;
    char text[MANIFEST_MAX + 200];
    memcpy(text, body, n);
    if (n == 0 || text[n - 1] != '\n') text[n++] = '\n';
    uint8_t sig[crypto_sign_BYTES];
    char b64[sodium_base64_ENCODED_LEN(crypto_sign_BYTES, sodium_base64_VARIANT_ORIGINAL)];
    crypto_sign_detached(sig, NULL, (const uint8_t *)text, n, s_sk);
    sodium_bin2base64(b64, sizeof(b64), sig, sizeof(sig), sodium_base64_VARIANT_ORIGINAL);
    const size_t at = n + 4 + 10; // a character in the middle of the signature
    n += snprintf(text + n, sizeof(text) - n, "sig %s\n", b64);
    check(text, n, false);
    // The same with another signature: what a forger without the key would send
    text[at] = text[at] == 'A' ? 'B' : 'A';
    check(text, n, true);
    return 0;
}
