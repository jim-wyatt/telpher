// PC test of main/manifest.c and main/trial_rule.h; run by test/update.sh.
//
// An update is only installed if its manifest carries two valid signatures,
// Ed25519 from the key in main/update_key.h and ML-DSA-65 from the one in
// main/update_key_pq.h (see tools/publish.py). Anyone who could slip past
// manifest_read() could put any program on the Tab5, so this tries hard to
// make it accept something it shouldn't: each signature forged or left out,
// every single changed bit, every cut-off length, extra text. It is built with
// AddressSanitizer (test/update.sh), so reading even one byte too far fails
// the test. For manifests made here, libsodium signs (the library the app
// checks with) and test/mldsa_signer.c; publish.py's own come from openssl.
//
//   update_test PUBLIC_KEY PUBLIC_KEY_PQ MANIFEST2 MANIFEST FORGED_MANIFEST2
//
// MANIFEST2 and MANIFEST: what publish.py made for one update.
// FORGED_MANIFEST2: the same text, its Ed25519 signature from another key, and
// a right ML-DSA signature of that.
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "manifest.h"
#include "mldsa_signer.h"
#include "trial_rule.h"

static int s_failed;
static void check(const char *what, bool ok) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); s_failed += !ok; }
static size_t load(const char *path, void *out, size_t cap)
{
    FILE *f = fopen(path, "rb");
    if (!f) exit(2);
    const size_t n = fread(out, 1, cap, f);
    fclose(f);
    return n;
}

// s_pub, s_pub_pq: the keys test/update.sh signed MANIFEST2 with. s_pk, s_sk and
// s_pk_pq, s_sk_pq: key pairs made here, to sign manifests that are genuine but
// wrong inside.
static uint8_t s_pub[32], s_pk[32], s_sk[64];
static uint8_t s_pub_pq[MLDSA65_KEY_LEN], s_pk_pq[MLDSA65_KEY_LEN], s_sk_pq[SIGNER_SECRET_LEN];
static manifest_t s_m;    // what the last reading gave
static const char *s_why; // and what was wrong

// Is this manifest2 (with a buffer of exactly its size, so that reading past it
// is noticed) accepted?
static bool reads(const void *data, size_t len, const uint8_t *pk, const uint8_t *pk_pq)
{
    uint8_t *copy = malloc(len ? len : 1);
    memcpy(copy, data, len);
    const bool ok = manifest_read(copy, len, pk, pk_pq, &s_m, &s_why);
    free(copy);
    if (ok != (s_why == NULL)) exit(3); // a reason if and only if it was refused
    return ok;
}
static bool genuine(const void *data, size_t len)
{
    return reads(data, len, s_pub, s_pub_pq);
}
static bool why(const char *text)
{
    return s_why && strstr(s_why, text);
}

// The n bytes of a manifest, any, with a right ML-DSA signature from s_sk_pq behind them
static size_t add_pq(uint8_t *out, const void *text, size_t n, const char *context)
{
    memcpy(out, text, n);
    signer_sign(out + n, out, n, context, s_sk_pq);
    return n + MLDSA65_SIG_LEN;
}
static size_t with_sig(char *text, size_t cap,
                       const char *body) // the manifest: body and its Ed25519 signature
{
    uint8_t sig[64];
    char b64[100];
    crypto_sign_detached(sig, NULL, (const uint8_t *)body, strlen(body), s_sk);
    sodium_bin2base64(b64, sizeof(b64), sig, 64, sodium_base64_VARIANT_ORIGINAL);
    return snprintf(text, cap, "%ssig %s\n", body, b64);
}
static bool signed_ok(const char *body) // signed properly, twice, so only the content can be wrong
{
    static uint8_t file[MANIFEST2_MAX + 3000];
    char text[3000];
    const size_t n = with_sig(text, sizeof(text), body);
    const bool ok = reads(file, add_pq(file, text, n, MANIFEST2_CONTEXT), s_pk, s_pk_pq);
    if (!ok && !why("signed, but")) { // the signatures must not be what is wrong here
        printf("FAIL refused for another reason than its content: %s\n", s_why);
        exit(3);
    }
    return ok;
}

int main(int argc, char **argv)
{
    if (argc != 6 || sodium_init() < 0 || load(argv[1], s_pub, 32) != 32 ||
        load(argv[2], s_pub_pq, sizeof(s_pub_pq)) != sizeof(s_pub_pq))
        return 2;
    static uint8_t good[MANIFEST2_MAX], bad[3 * MANIFEST2_MAX];
    static char old[MANIFEST_MAX + 1];
    const size_t n = load(argv[3], good, sizeof(good)), n_old = load(argv[4], old, MANIFEST_MAX);
    uint8_t seed[32];
    randombytes_buf(seed, sizeof(seed));
    crypto_sign_keypair(s_pk, s_sk);
    signer_keys(s_pk_pq, s_sk_pq, seed);

    check("genuine: accepted", genuine(good, n));
    check("its fields", !strcmp(s_m.version, "20261218.204512") && s_m.size == 5000 &&
                            !strcmp(s_m.note, "fix the status bar"));
    check("manifest2 is manifest and an ML-DSA signature",
          n == n_old + MLDSA65_SIG_LEN && !memcmp(good, old, n_old));
    check("Ed25519 signature from another key, ML-DSA right: refused",
          !genuine(bad, load(argv[5], bad, sizeof(bad))) && why("the Ed25519 signature"));
    check("the same for another Ed25519 key in the build: refused",
          !reads(good, n, s_pk, s_pub_pq) && why("the Ed25519 signature"));
    check("Ed25519 right, ML-DSA signature from another key: refused",
          !genuine(bad, add_pq(bad, good, n_old, MANIFEST2_CONTEXT)) &&
              why("the ML-DSA signature"));
    check("the same for another ML-DSA key in the build: refused",
          !reads(good, n, s_pub, s_pk_pq) && why("the ML-DSA signature"));
    check("neither right: refused", !reads(good, n, s_pk, s_pk_pq) && why("both"));

    // The second signature left out, or something else in its place: what someone
    // who can forge Ed25519 would try
    check("the old manifest alone: refused", !genuine(old, n_old) && why("length"));
    memcpy(bad, old, n_old);
    memset(bad + n_old, 0, MLDSA65_SIG_LEN);
    check("zeros for the ML-DSA signature: refused",
          !genuine(bad, n) && why("the ML-DSA signature"));
    memset(bad + n_old, '\n', MLDSA65_SIG_LEN);
    check("empty lines for it: refused", !genuine(bad, n) && why("the ML-DSA signature"));
    check("nothing before the ML-DSA signature: refused",
          !genuine(good + n_old, MLDSA65_SIG_LEN) && why("length"));

    bool any = false;
    for (size_t i = 0; i < n;
         i++) { // every single-bit change of the text; of the ML-DSA signature one bit in each byte
        for (int bit = 0; bit < (i < n_old ? 8 : 1); bit++) {
            const int b = i < n_old ? bit : (int)(i % 8);
            memcpy(bad, good, n);
            bad[i] ^= 1 << b;
            if (genuine(bad, n)) {
                any = true;
                printf("     accepted: byte %zu bit %d\n", i, b);
            }
            // A bit of the text breaks both, of the ML-DSA signature only that one
            else if (!why(i < n_old ? "both" : "the ML-DSA signature")) {
                any = true;
                printf("     byte %zu bit %d: %s\n", i, b, s_why);
            }
        }
    }
    check("any one bit changed: refused", !any);
    any = false;
    for (size_t i = 0; i < n; i++)
        any |= genuine(good, i);
    check("cut off anywhere: refused", !any);
    any = false;
    for (size_t i = 1; i < n; i += 7)
        any |= genuine(good + i, n - i);
    check("the beginning missing: refused", !any);
    memcpy(bad, good, n);
    strcpy((char *)bad + n, "size 1\n");
    check("something added at the end: refused", !genuine(bad, n + 7) && !genuine(bad, n + 1));
    memcpy(bad + n_old, "size 1\n", 7);
    memcpy(bad + n_old + 7, good + n_old, MLDSA65_SIG_LEN);
    check("something added between text and signature: refused",
          !genuine(bad, n + 7) && why("both"));
    memset(bad, 'a', sizeof(bad));
    check("far too long: refused", !genuine(bad, sizeof(bad)) && why("length"));
    check("a byte more than the longest: refused",
          !genuine(bad, MANIFEST2_MAX + 1) && why("length"));
    check("the longest: looked at, and refused", !genuine(bad, MANIFEST2_MAX) && why("both"));

    // The old manifest, which only says whether the server is the right one
    check("the old manifest: genuine", manifest_old_genuine(old, n_old, s_pub));
    check("with another key: not", !manifest_old_genuine(old, n_old, s_pk));
    any = manifest_old_genuine((const char *)good, n, s_pub) || manifest_old_genuine(old, 0, s_pub);
    for (size_t i = 0; i < n_old; i++) {
        char *cut = malloc(n_old);
        memcpy(cut, old, n_old);
        any |= manifest_old_genuine(cut, i, s_pub);
        cut[i] ^= 1;
        any |= manifest_old_genuine(cut, n_old, s_pub);
        free(cut);
    }
    check("changed, cut off, or manifest2 instead: not", !any);

#define H "tab5-cyberdeck-update 1\n"
#define V "version 20261218.204512\n"
#define S "sha256 9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08\n"
    check("signed, well formed: accepted", signed_ok(H V "size 5\n" S "note hi\n"));
    check("another format number: refused", !signed_ok("tab5-cyberdeck-update 2\n" V "size 5\n" S "note hi\n"));
    check("bad version: refused", !signed_ok(H "version 2026\nsize 5\n" S "note hi\n"));
    check("bad sizes: refused", !signed_ok(H V "size 0\n" S "note hi\n") && !signed_ok(H V "size -1\n" S "note hi\n") &&
          !signed_ok(H V "size 5x\n" S "note hi\n") && !signed_ok(H V "size 99999999999999999999\n" S "note hi\n"));
    check("bad hash: refused", !signed_ok(H V "size 5\nsha256 9f86\nnote hi\n"));
    check("control characters in the note: refused", !signed_ok(H V "size 5\n" S "note \x1b[2J\n"));
    check("lines missing or in another order: refused", !signed_ok(H V S "note hi\n") && !signed_ok(H "size 5\n" V S "note hi\n"));
    check("extra line: refused", !signed_ok(H V "size 5\n" S "note hi\nmore x\n"));
    // A genuine signature on a manifest that is wrong inside: the server's key may
    // have been taken, or publish.py has a bug. The Tab5 still checks each line.
    check("the largest size, 16 MB: accepted",
          signed_ok(H V "size 16777216\n" S "note hi\n") && s_m.size == 16777216);
    check("a byte more: refused", !signed_ok(H V "size 16777217\n" S "note hi\n"));
    check("a size that starts with no digit: refused",
          !signed_ok(H V "size a5\n" S "note hi\n") && !signed_ok(H V "size  5\n" S "note hi\n") &&
              !signed_ok(H V "size +5\n" S "note hi\n"));
    check("a hash of 64 characters that aren't hex: refused",
          !signed_ok(
              H V "size 5\nsha256 "
                  "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a0g\nnote hi\n"));
    check("a hash too long: refused",
          !signed_ok(
              H V "size 5\nsha256 "
                  "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a0800\nnote hi\n"));
    check("a field name that only starts right: refused",
          !signed_ok(H V "size:5\n" S "note hi\n") && !signed_ok(H V "size 5\n" S "notes hi\n"));
    check("DEL or a byte above 127 in the note: refused",
          !signed_ok(H V "size 5\n" S "note a\x7f\n") &&
              !signed_ok(H V "size 5\n" S "note caf\xc3\xa9\n"));
    char note[300];
    snprintf(note, sizeof(note), H V "size 5\n" S "note %0*d\n", (int)sizeof(s_m.note), 0);
    bool ok = !signed_ok(note);
    snprintf(note, sizeof(note), H V "size 5\n" S "note %0*d\n", (int)sizeof(s_m.note) - 1, 0);
    check("a note too long for the screen's line: refused; one shorter: whole",
          ok && signed_ok(note) && strlen(s_m.note) == sizeof(s_m.note) - 1);
    // Our keys' signatures are right in all of these, so only what is named is wrong
    char text[MANIFEST_MAX + 1], cut[MANIFEST_MAX + 1];
    const size_t k = with_sig(text, sizeof(text), H V "size 5\n" S "note hi\n");
    check("our own, for the next ones: accepted",
          reads(bad, add_pq(bad, text, k, MANIFEST2_CONTEXT), s_pk, s_pk_pq));
    check("signed for another purpose (another context): refused",
          !reads(bad, add_pq(bad, text, k, "telpher-update-pq-2"), s_pk, s_pk_pq) &&
              why("the ML-DSA signature") && !reads(bad, add_pq(bad, text, k, ""), s_pk, s_pk_pq));
    {
        // Two genuine updates, the ML-DSA signature of one behind the text of the other
        char other[MANIFEST_MAX + 1];
        const size_t j = with_sig(other, sizeof(other), H V "size 6\n" S "note hi\n");
        add_pq(bad, other, j, MANIFEST2_CONTEXT);
        memcpy(bad, text, k);
        check("the ML-DSA signature of another update: refused",
              j == k && !reads(bad, k + MLDSA65_SIG_LEN, s_pk, s_pk_pq) &&
                  why("the ML-DSA signature"));
    }
    memcpy(cut, text, k);
    cut[5] = '\0';
    check("a NUL byte inside: refused",
          !reads(bad, add_pq(bad, cut, k, MANIFEST2_CONTEXT), s_pk, s_pk_pq) &&
              why("the Ed25519 signature"));
    {
        // A signature line that is base64, but one byte short of a signature
        const char *sig = strstr(text, "\nsig ") + 5;
        uint8_t raw[64];
        size_t len = 0;
        char b64[100];
        sodium_base642bin(raw, sizeof(raw), sig, strcspn(sig, "\n"), NULL, &len, NULL,
                          sodium_base64_VARIANT_ORIGINAL);
        sodium_bin2base64(b64, sizeof(b64), raw, 63, sodium_base64_VARIANT_ORIGINAL);
        const int j = snprintf(cut, sizeof(cut), "%.*s%s\n", (int)(sig - text), text, b64);
        check("an Ed25519 signature one byte short: refused",
              len == 64 && !reads(bad, add_pq(bad, cut, j, MANIFEST2_CONTEXT), s_pk, s_pk_pq) &&
                  why("the Ed25519 signature"));
    }
    {
        // A line after the sig line, covered by the second signature only
        const int j = snprintf(cut, sizeof(cut), "%ssize 6\n", text);
        check("a line after the sig line: refused",
              !reads(bad, add_pq(bad, cut, j, MANIFEST2_CONTEXT), s_pk, s_pk_pq) &&
                  why("the Ed25519 signature"));
    }

    check("newer, same, older", version_newer("20261218.204512", "20261218.204511") && version_newer("20270101.000000", "20261231.235959") &&
          !version_newer("20261218.204512", "20261218.204512") && !version_newer("20261218.204511", "20261218.204512"));
    check("any version is newer than one of another form (a build of your own)",
          version_newer("20261218.204512", "") && version_newer("20261218.204512", "1.2.3") &&
              version_newer("20000101.000000", "dev"));
    check("nonsense is never newer", !version_newer("99999999", "20261218.204512") && !version_newer("9999999a.000000", "20261218.204512"));

    // The trial of a new version: only the right server itself can send it back
    check("trial: the old manifest is there and genuine, manifest2 isn't: counts against it",
          trial_old_manifest(SSH_ENDED, true) == BROKEN);
    check("trial: nor is the old one, or it isn't genuine: no proof",
          trial_old_manifest(SSH_FAILED, false) == NO_PROOF &&
              trial_old_manifest(SSH_ENDED, false) == NO_PROOF);
    check("trial: asking for the old one failed: as for manifest2",
          trial_old_manifest(SSH_LOST, false) == UNSURE &&
              trial_old_manifest(SSH_LOST, true) == UNSURE &&
              trial_old_manifest(SSH_UNREACHABLE, false) == UNSURE &&
              trial_old_manifest(SSH_REFUSED, false) == NO_PROOF &&
              trial_old_manifest(SSH_SIGNATURE_REFUSED, false) == BROKEN);
    check("trial: genuine manifest proves it", trial_attempt(SSH_ENDED, true) == WORKS);
    check("trial: a manifest that is not genuine counts against it", trial_attempt(SSH_ENDED, false) == BROKEN);
    check("trial: the checked server refuses our signature: counts against it", trial_attempt(SSH_SIGNATURE_REFUSED, false) == BROKEN);
    check("trial: key exchange failed or connection lost (anyone on the network can do that): unsure",
          trial_attempt(SSH_LOST, false) == UNSURE && trial_attempt(SSH_LOST, true) == UNSURE);
    check("trial: nobody answered: unsure", trial_attempt(SSH_UNREACHABLE, false) == UNSURE);
    check("trial: refused (unknown or changed host key, wants a password) or no files: no proof",
          trial_attempt(SSH_REFUSED, false) == NO_PROOF && trial_attempt(SSH_FAILED, false) == NO_PROOF);
    printf(s_failed ? "%d FAILED\n" : "all passed\n", s_failed);
    return s_failed != 0;
}
