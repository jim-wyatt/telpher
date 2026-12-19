// PC test of main/manifest.c and main/trial_rule.h; run by test/update.sh.
//
// An update is only installed if its manifest carries a valid Ed25519
// signature from the key in main/update_key.h (see tools/publish.py). Anyone
// who could slip past manifest_read() could put any program on the Tab5, so
// this tries hard to make it accept something it shouldn't: a forged
// signature, every single changed bit, every cut-off length, extra text. It
// is built with AddressSanitizer (test/update.sh), so reading even one byte
// too far fails the test. libsodium does the PC's own signing here, the same
// library the app checks with.
//
//   update_test PUBLIC_KEY GOOD_MANIFEST FORGED_MANIFEST
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "manifest.h"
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

// s_pub: the key test/update.sh signed GOOD_MANIFEST with. s_pk, s_sk: a key
// pair made here, to sign manifests that are genuine but wrong inside.
static uint8_t s_pub[32], s_pk[32], s_sk[64];
static manifest_t s_m;                  // what the last signed_ok() read
static bool signed_ok(const char *body) // signed properly, so only the content can be wrong
{
    uint8_t sig[64];
    char b64[100], text[3000];
    crypto_sign_detached(sig, NULL, (const uint8_t *)body, strlen(body), s_sk);
    sodium_bin2base64(b64, sizeof(b64), sig, 64, sodium_base64_VARIANT_ORIGINAL);
    const int n = snprintf(text, sizeof(text), "%ssig %s\n", body, b64);
    return manifest_read(text, n, s_pk, &s_m);
}

int main(int argc, char **argv)
{
    if (argc != 4 || sodium_init() < 0 || load(argv[1], s_pub, 32) != 32) return 2;
    char good[2000], bad[2000];
    const size_t n = load(argv[2], good, sizeof(good));
    manifest_t m;
    check("genuine: accepted", manifest_read(good, n, s_pub, &m));
    check("its fields", !strcmp(m.version, "20261218.204512") && m.size == 5000 && !strcmp(m.note, "fix the status bar"));
    check("signed with another key: refused", !manifest_read(bad, load(argv[3], bad, sizeof(bad)), s_pub, &m));

    bool any = false;
    for (size_t i = 0; i < n; i++) for (int bit = 0; bit < 8; bit++) { // every single-bit change
        memcpy(bad, good, n);
        bad[i] ^= 1 << bit;
        if (manifest_read(bad, n, s_pub, &m)) { any = true; printf("     accepted: byte %zu bit %d\n", i, bit); }
    }
    check("any one bit changed: refused", !any);
    any = false;
    for (size_t i = 0; i < n; i++) { // the exact buffer size, so that reading past it is caught
        char *cut = malloc(i ? i : 1);
        memcpy(cut, good, i);
        any |= manifest_read(cut, i, s_pub, &m) && i != n - 1;
        free(cut);
    }
    check("cut off anywhere: refused", !any);
    memcpy(bad, good, n); strcpy(bad + n, "size 1\n");
    check("something added at the end: refused", !manifest_read(bad, n + 7, s_pub, &m));
    memset(bad, 'a', sizeof(bad));
    check("far too long: refused", !manifest_read(bad, sizeof(bad), s_pub, &m));

    crypto_sign_keypair(s_pk, s_sk);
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
    memcpy(bad, good, n);
    bad[5] = '\0';
    check("a NUL byte inside: refused", !manifest_read(bad, n, s_pub, &m));
    {
        // A signature line that is base64, but one byte short of a signature
        char text[2000];
        const char *sig = strstr(good, "\nsig ") + 5;
        uint8_t raw[64];
        size_t len = 0;
        char b64[100];
        sodium_base642bin(raw, sizeof(raw), sig, strcspn(sig, "\n"), NULL, &len, NULL,
                          sodium_base64_VARIANT_ORIGINAL);
        sodium_bin2base64(b64, sizeof(b64), raw, 63, sodium_base64_VARIANT_ORIGINAL);
        const int k = snprintf(text, sizeof(text), "%.*s%s\n", (int)(sig - good), good, b64);
        check("a signature one byte short: refused",
              len == 64 && !manifest_read(text, k, s_pub, &m));
    }

    check("newer, same, older", version_newer("20261218.204512", "20261218.204511") && version_newer("20270101.000000", "20261231.235959") &&
          !version_newer("20261218.204512", "20261218.204512") && !version_newer("20261218.204511", "20261218.204512"));
    check("any version is newer than one of another form (a build of your own)",
          version_newer("20261218.204512", "") && version_newer("20261218.204512", "1.2.3") &&
              version_newer("20000101.000000", "dev"));
    check("nonsense is never newer", !version_newer("99999999", "20261218.204512") && !version_newer("9999999a.000000", "20261218.204512"));

    // The trial of a new version: only the right server itself can send it back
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
