/*
 * PC test of components/mldsa, the ML-DSA-65 signature check; run by
 * test/mldsa.sh, which gives it a file of published test vectors, one per line:
 *   NAME valid|invalid KEY MESSAGE CONTEXT SIGNATURE     (hex; - for empty)
 * First our own cases, all from one genuine signature (test/mldsa_sample.h):
 * it passes, and nothing else does. Every buffer is a block of its own of
 * exactly the right size, so AddressSanitizer notices one byte read too many.
 */
#include <string.h>

#include "mldsa_sample.h"

typedef struct {
    uint8_t *p;
    size_t len;
} bytes_t;

static int s_failed, s_checks;

static void check(bool ok, const char *what)
{
    s_checks++;
    if (ok) return;
    s_failed++;
    printf("FAIL %s\n", what);
}

static bytes_t copy(const void *from, size_t len)
{
    bytes_t b = {malloc(len ? len : 1), len};
    if (!b.p) exit(2);
    memcpy(b.p, from, len);
    return b;
}

static bool verify(bytes_t sig, bytes_t msg, bytes_t context, bytes_t key)
{
    return mldsa65_verify(sig.p, sig.len, msg.p, msg.len, context.p, context.len, key.p, key.len);
}

// One bit of each byte changed, one at a time: none may pass
static void flip(const char *what, bytes_t b, const bytes_t c[4])
{
    int passed = 0;
    for (size_t i = 0; i < b.len; i++) {
        b.p[i] ^= 1 << i % 8;
        passed += verify(c[0], c[1], c[2], c[3]);
        b.p[i] ^= 1 << i % 8;
    }
    check(passed == 0, what);
}

static void own_cases(void)
{
    bytes_t sig = copy(s_sig, sizeof(s_sig)), key = copy(s_key, sizeof(s_key));
    bytes_t msg = copy(SAMPLE_MSG, strlen(SAMPLE_MSG));
    bytes_t context = copy(SAMPLE_CONTEXT, strlen(SAMPLE_CONTEXT));
    const bytes_t all[4] = {sig, msg, context, key};

    check(verify(sig, msg, context, key), "the genuine signature");
    flip("one bit changed in the signature", sig, all);
    flip("one bit changed in the message", msg, all);
    flip("one bit changed in the context", context, all);
    flip("one bit changed in the key", key, all);
    check(verify(sig, msg, context, key), "the genuine signature, again");

    bytes_t other = copy("telpher-update-pq-2", 19), empty = copy("", 0);
    check(!verify(sig, msg, other, key), "another context");
    check(!verify(sig, msg, empty, key), "no context");
    check(!verify(sig, empty, context, key), "an empty message");
    // The context must not run over into the message: "ab" + "c" is not "a" + "bc"
    bytes_t longer = copy(SAMPLE_CONTEXT "a", strlen(SAMPLE_CONTEXT) + 1);
    bytes_t rest = copy(SAMPLE_MSG + 1, strlen(SAMPLE_MSG) - 1);
    check(!verify(sig, rest, longer, key), "a byte moved from the message to the context");

    int passed = 0;
    for (size_t len = 0; len < sizeof(s_sig); len++) {
        bytes_t part = copy(s_sig, len);
        passed += verify(part, msg, context, key);
        free(part.p);
    }
    check(passed == 0, "a signature cut short");
    uint8_t text[MLDSA65_SIG_LEN + 1] = {0};
    memcpy(text, s_sig, sizeof(s_sig));
    bytes_t sig1 = copy(text, sizeof(text));
    check(!verify(sig1, msg, context, key), "a signature with a byte more");
    memset(text, 0, sizeof(text));
    memcpy(text, s_key, sizeof(s_key));
    bytes_t key1 = copy(text, sizeof(s_key) + 1), key0 = copy(s_key, sizeof(s_key) - 1);
    check(!verify(sig, msg, context, key1), "a key with a byte more");
    check(!verify(sig, msg, context, key0), "a key with a byte less");

    const bytes_t none = {NULL, 0};
    check(!verify((bytes_t){NULL, sig.len}, msg, context, key), "no signature");
    check(!verify(sig, msg, context, (bytes_t){NULL, key.len}), "no key");
    check(!verify(sig, (bytes_t){NULL, 5}, context, key), "a message that isn't there");
    check(!verify(sig, msg, (bytes_t){NULL, 5}, key), "a context that isn't there");
    check(!verify(sig, none, none, key), "no message and no context");

    const bytes_t used[] = {sig, key, msg, context, other, empty, longer, rest, sig1, key1, key0};
    for (size_t i = 0; i < sizeof(used) / sizeof(used[0]); i++)
        free(used[i].p);
}

static bytes_t from_hex(const char *hex)
{
    if (!strcmp(hex, "-")) return copy("", 0);
    const size_t len = strlen(hex) / 2;
    bytes_t b = {malloc(len), len};
    if (!b.p) exit(2);
    for (size_t i = 0; i < len; i++) {
        unsigned v;
        if (sscanf(hex + 2 * i, "%2x", &v) != 1) exit(2);
        b.p[i] = (uint8_t)v;
    }
    return b;
}

static void vectors(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) exit(2);
    char *line = NULL;
    size_t cap = 0;
    int valid = 0, invalid = 0, other_key = 0;
    while (getline(&line, &cap, f) > 0) {
        char *field[6];
        int n = 0;
        for (char *t = strtok(line, " \n"); t && n < 6; t = strtok(NULL, " \n"))
            field[n++] = t;
        if (n != 6) exit(2);
        const bool want = !strcmp(field[1], "valid");
        bytes_t key = from_hex(field[2]), msg = from_hex(field[3]), context = from_hex(field[4]);
        bytes_t sig = from_hex(field[5]);
        check(verify(sig, msg, context, key) == want, field[0]);
        if (want) {
            valid++;
            // A genuine key, but not the one that signed our sample
            other_key += mldsa65_verify(s_sig, sizeof(s_sig), SAMPLE_MSG, strlen(SAMPLE_MSG),
                                        SAMPLE_CONTEXT, strlen(SAMPLE_CONTEXT), key.p, key.len);
        } else {
            invalid++;
        }
        free(key.p);
        free(msg.p);
        free(context.p);
        free(sig.p);
    }
    free(line);
    fclose(f);
    check(valid > 0 && invalid > 0, "vectors of both kinds");
    check(other_key == 0, "another genuine key");
    printf("     %d valid and %d invalid vectors\n", valid, invalid);
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    sample_load();
    own_cases();
    vectors(argv[1]);
    if (!s_failed) printf("ok   ML-DSA-65: %d checks\n", s_checks);
    return s_failed ? 1 : 0;
}
