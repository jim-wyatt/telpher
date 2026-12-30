/*
 * libFuzzer target: an update's manifest (main/manifest.c), as a hostile
 * server or network could send it. Built and run by test/fuzz.sh.
 *
 * The first byte says what the rest is, by its remainder when divided by 4:
 *   0, 2  the file manifest2 as it arrives, or the old manifest. A fuzzer can't
 *         forge a signature, so this reaches the part before the signature
 *         check: the length, finding the "sig" line, base64, and the two
 *         checks. The seed `genuine2` is accepted, and nothing else may be.
 *   1     the lines above "sig". This file signs them with its own two throw-away
 *         keys, so the fields after the check are read too: what a server could
 *         send if the owner's keys were stolen, or what tools/publish.py could
 *         get wrong.
 *   3     the same, but one of the two signatures is another key's (by the third
 *         bit of the first byte), or both are (the fourth): refused.
 */
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "manifest.h"
#include "mldsa_signer.h"

// Ours, and a forger's
static uint8_t s_pk[crypto_sign_PUBLICKEYBYTES], s_sk[2][crypto_sign_SECRETKEYBYTES];
static uint8_t s_pk_pq[MLDSA65_KEY_LEN], s_sk_pq[2][SIGNER_SECRET_LEN];
// The one manifest2 that the fuzzer may find accepted when it sends whole files:
// the seed `genuine2`, signed here again
static uint8_t s_genuine[MANIFEST2_MAX];
static size_t s_genuine_len;
#define GENUINE                                                                              \
    "tab5-cyberdeck-update 1\nversion 20261218.204512\nsize 2784624\n"                       \
    "sha256 9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08\nnote fix the " \
    "status bar\n"

// The n bytes of text in out get a sig line and the ML-DSA signature of all of it;
// key 1 of either pair is the forger's. The length then.
static size_t sign_both(uint8_t *out, size_t n, int key, int key_pq)
{
    uint8_t sig[crypto_sign_BYTES];
    char b64[sodium_base64_ENCODED_LEN(crypto_sign_BYTES, sodium_base64_VARIANT_ORIGINAL)];
    crypto_sign_detached(sig, NULL, out, n, s_sk[key]);
    sodium_bin2base64(b64, sizeof(b64), sig, sizeof(sig), sodium_base64_VARIANT_ORIGINAL);
    n += snprintf((char *)out + n, sizeof(b64) + 6, "sig %s\n", b64);
    signer_sign(out + n, out, n, MANIFEST2_CONTEXT, s_sk_pq[key_pq]);
    return n + MLDSA65_SIG_LEN;
}

int LLVMFuzzerInitialize(int *argc, char ***argv)
{
    // The same keys every time, so that a crash can be repeated from its input
    static const uint8_t SEEDS[2][32] = {{'t', 'e', 's', 't', ' ', 'o', 'n', 'l', 'y'},
                                         {'f', 'o', 'r', 'g', 'e', 'r'}};
    static uint8_t other[MLDSA65_KEY_LEN];
    if (sodium_init() < 0 || crypto_sign_seed_keypair(other, s_sk[1], SEEDS[1]) != 0 ||
        crypto_sign_seed_keypair(s_pk, s_sk[0], SEEDS[0]) != 0)
        exit(2);
    signer_keys(other, s_sk_pq[1], SEEDS[1]);
    signer_keys(s_pk_pq, s_sk_pq[0], SEEDS[0]);
    memcpy(s_genuine, GENUINE, strlen(GENUINE));
    s_genuine_len = sign_both(s_genuine, strlen(GENUINE), 0, 0);
    // To make the seed again: MAKE_SEED=test/libfuzzer/corpus/manifest/genuine2
    const char *path = getenv("MAKE_SEED");
    FILE *f = path ? fopen(path, "wb") : NULL;
    if (f) {
        fputc(0, f);
        fwrite(s_genuine, 1, s_genuine_len, f);
        fclose(f);
    }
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

enum { REFUSED, ANY, ONLY_GENUINE }; // what may come out

static void check(const uint8_t *data, size_t len, int may)
{
    uint8_t *copy =
        malloc(len ? len : 1); // a block of its own, so that reading past its end is noticed
    memcpy(copy, data, len);
    manifest_t m;
    const char *why;
    const bool ok = manifest_read(copy, len, s_pk, s_pk_pq, &m, &why);
    free(copy);
    if (ok != (why == NULL)) __builtin_trap(); // update.c logs the reason
    const bool genuine = len == s_genuine_len && !memcmp(data, s_genuine, len);
    if (may == ONLY_GENUINE && ok != genuine) __builtin_trap();
    if (!ok) return;
    if (may == REFUSED) __builtin_trap(); // only both right keys' signatures count
    // What update.c relies on once a manifest was accepted
    if (!version_valid(m.version) || m.size < 1 || m.size > 16 * 1024 * 1024) __builtin_trap();
    if (!printable(m.version, sizeof(m.version)) || !printable(m.note, sizeof(m.note))) __builtin_trap();
    char other[VERSION_LEN + 1] = "";
    snprintf(other, sizeof(other), "%s", m.note);
    versions(m.version, other);
}

// The old manifest, which a trial asks for when there is no manifest2
static void check_old(const uint8_t *data, size_t len)
{
    char *copy = malloc(len ? len : 1);
    memcpy(copy, data, len);
    const size_t n = s_genuine_len - MLDSA65_SIG_LEN;
    if (manifest_old_genuine(copy, len, s_pk) != (len == n && !memcmp(data, s_genuine, n)))
        __builtin_trap();
    free(copy);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1) return 0;
    const uint8_t *body = data + 1;
    size_t n = size - 1;
    if (!(data[0] & 1)) {
        check(body, n, ONLY_GENUINE);
        check_old(body, n);
        char a[VERSION_LEN + 1] = "", b[VERSION_LEN + 1] = "";
        if (n >= 2 * VERSION_LEN) {
            memcpy(a, body, VERSION_LEN);
            memcpy(b, body + VERSION_LEN, VERSION_LEN);
        }
        versions(a, b);
        return 0;
    }
    if (n > MANIFEST_MAX) return 0;
    static uint8_t file[MANIFEST2_MAX + 200];
    memcpy(file, body, n);
    if (n == 0 || file[n - 1] != '\n') file[n++] = '\n';
    if (data[0] & 2) { // what a forger would send who has broken one of the two, or neither
        const bool both = data[0] & 8, pq = data[0] & 4;
        n = sign_both(file, n, both || !pq, both || pq);
        check(file, n, REFUSED);
        return 0;
    }
    n = sign_both(file, n, 0, 0);
    check(file, n, ANY);
    return 0;
}
