/*
 * Reading and checking an update's manifest. It looks like this:
 *
 *   tab5-cyberdeck-update 1
 *   version 20261218.204512
 *   size 2784624
 *   sha256 9f86d081884c7d65...
 *   note fix the status bar
 *   sig <Ed25519 signature of everything above, in base64>
 *
 * That is the file `manifest`, which versions that know one signature read. The
 * file this version reads, `manifest2`, is the same and then 3309 bytes more: a
 * second signature, ML-DSA-65, of everything before it, the sig line too.
 *
 * Ed25519 is a signature scheme: whoever has the private key can sign a text,
 * and anyone with the public key can check that it was signed by that key and
 * not changed since. ML-DSA (FIPS 204) is another one, built so that a quantum
 * computer is not known to be able to forge it, which one day may forge
 * Ed25519. It is young, so both must be right: whoever breaks one still can't
 * install anything (docs/design-update-pq.md). The private keys stay on the
 * computer that builds updates (tools/publish.py); the public keys are built
 * into the app (main/update_key.h, main/update_key_pq.h). A SHA-256 hash is a
 * 32-byte fingerprint of data: change a single byte, and it comes out
 * completely different.
 *
 * The signatures cover the hash and the hash covers the image, so a few
 * kilobytes vouch for megabytes. The order of the lines is fixed: the less a
 * parser accepts, the less can go wrong. No field is read before both
 * signatures have been checked. The first line keeps the project's first name:
 * published updates stay valid.
 *
 * update.c calls manifest_read(); test/update.sh feeds it good and bad ones on
 * the PC. docs/how-it-works.md lists it under updates.
 */
#include "manifest.h"

#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The version is the UTC build time, "YYYYMMDD.HHMMSS" (manifest.h).
bool version_valid(const char *v)
{
    if (strlen(v) != VERSION_LEN) return false;
    for (int i = 0; i < VERSION_LEN; i++) {
        if (i == 8 ? v[i] != '.' : v[i] < '0' || v[i] > '9') return false;
    }
    return true;
}

// Same length, biggest unit first: alphabetical order is order in time.
bool version_newer(const char *v, const char *than) { return version_valid(v) && (!version_valid(than) || strcmp(v, than) > 0); }

// Copies the rest of a line that starts with `name `, and moves on to the next.
static bool field(const char **p, const char *name, char *out, size_t cap)
{
    const size_t n = strlen(name);
    if (strncmp(*p, name, n) || (*p)[n] != ' ') return false;
    const char *v = *p + n + 1, *end = strchr(v, '\n');
    if (!end || (size_t)(end - v) >= cap) return false;
    for (const char *c = v; c < end; c++) if (*c < 0x20 || *c > 0x7e) return false; // it will be printed
    memcpy(out, v, end - v);
    out[end - v] = '\0';
    *p = end + 1;
    return true;
}

// Copies the len bytes of a `manifest` into text, as a string, and checks its
// Ed25519 signature: the last line, which covers everything before it. The
// start of that line, or NULL if the signature is not right.
static const char *signed_until(char text[MANIFEST_MAX + 1], const void *data, size_t len,
                                const uint8_t public_key[32])
{
    char value[100];
    uint8_t sig[crypto_sign_BYTES];
    size_t n = 0;
    if (len > MANIFEST_MAX || memchr(data, '\0', len)) return NULL;
    memcpy(text, data, len);
    text[len] = '\0';

    const char *s = strstr(text, "\nsig ");
    if (!s) return NULL;
    const char *p = ++s;
    if (!field(&p, "sig", value, sizeof(value)) || *p) return NULL; // nothing may follow it
    if (sodium_base642bin(sig, sizeof(sig), value, strlen(value), NULL, &n, NULL,
                          sodium_base64_VARIANT_ORIGINAL) != 0 ||
        n != sizeof(sig))
        return NULL;
    return crypto_sign_ed25519_verify_detached(sig, (const unsigned char *)text, s - text,
                                               public_key) == 0
               ? s
               : NULL;
}

bool manifest_old_genuine(const char *data, size_t len, const uint8_t public_key[32])
{
    char text[MANIFEST_MAX + 1];
    return signed_until(text, data, len, public_key) != NULL;
}

// The lines above the signature, in their fixed order. s: where they must end.
static bool fields(const char *text, const char *s, manifest_t *out)
{
    char value[100], *end;
    size_t n = 0;
    const char *p = text;
    if (!field(&p, "tab5-cyberdeck-update", value, sizeof(value)) || strcmp(value, "1")) return false;
    if (!field(&p, "version", out->version, sizeof(out->version)) || !version_valid(out->version)) return false;
    if (!field(&p, "size", value, sizeof(value)) || value[0] < '1' || value[0] > '9') return false;
    // Starts with 1-9 above: no sign, no leading zeros, no empty number.
    const unsigned long size = strtoul(value, &end, 10);
    if (*end || size > 16 * 1024 * 1024) return false;
    out->size = size;
    if (!field(&p, "sha256", value, sizeof(value)) || strlen(value) != 64 ||
        sodium_hex2bin(out->sha256, sizeof(out->sha256), value, 64, NULL, &n, NULL) != 0 || n != 32) return false;
    return field(&p, "note", out->note, sizeof(out->note)) && p == s;
}

// Where the signature starts follows from the length alone, so nothing has to
// be read to find it. Both are always checked, so that the log can say which
// one is wrong.
bool manifest_read(const void *data, size_t len, const uint8_t public_key[32],
                   const uint8_t public_key_pq[MLDSA65_KEY_LEN], manifest_t *out, const char **why)
{
    char text[MANIFEST_MAX + 1];
    memset(out, 0, sizeof(*out));
    *why = "wrong length";
    if (len <= MLDSA65_SIG_LEN || len > MANIFEST2_MAX) return false;
    const size_t n = len - MLDSA65_SIG_LEN;
    const char *s = signed_until(text, data, n, public_key);
    const bool pq =
        mldsa65_verify((const uint8_t *)data + n, MLDSA65_SIG_LEN, data, n, MANIFEST2_CONTEXT,
                       strlen(MANIFEST2_CONTEXT), public_key_pq, MLDSA65_KEY_LEN);
    *why = !s && !pq ? "both signatures are wrong"
           : !s      ? "the Ed25519 signature is wrong"
                     : "the ML-DSA signature is wrong";
    if (!s || !pq) return false;
    *why = "signed, but not a manifest this version can read";
    if (!fields(text, s, out)) return false;
    *why = NULL;
    return true;
}
