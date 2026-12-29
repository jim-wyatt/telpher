/*
 * One genuine ML-DSA-65 signature, for test/mldsa_test.c and the fuzz target
 * test/libfuzzer/mldsa.c. OpenSSL 3.5.5 made it, so another implementation than
 * the one tested, with a throw-away key; the private half was not kept:
 *   openssl genpkey -algorithm ML-DSA-65 -out k.pem
 *   openssl pkey -in k.pem -pubout -outform DER | tail -c 1952 > test/libfuzzer/mldsa-key.bin
 *   openssl pkeyutl -sign -rawin -inkey k.pem -in MESSAGE -pkeyopt context-string:CONTEXT \
 *       -out test/libfuzzer/corpus/mldsa/genuine
 * The signature is a seed of the fuzz target at the same time.
 */
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "mldsa_verify.h"

#define SAMPLE_MSG     "a test message, signed with a throw-away key\n"
#define SAMPLE_CONTEXT "telpher-update-pq-1" // as docs/design-update-pq.md has it

static uint8_t s_key[MLDSA65_KEY_LEN], s_sig[MLDSA65_SIG_LEN];

static void sample_file(const char *path, uint8_t *out, size_t len)
{
    FILE *f = fopen(path, "rb");
    if (!f || fread(out, 1, len, f) != len || fgetc(f) != EOF) {
        fprintf(stderr, "%s: not there, or not %zu bytes\n", path, len);
        exit(2);
    }
    fclose(f);
}

// LIBFUZZER_DIR: the folder test/libfuzzer (the scripts set it)
static void sample_load(void)
{
    sample_file(LIBFUZZER_DIR "/mldsa-key.bin", s_key, sizeof(s_key));
    sample_file(LIBFUZZER_DIR "/corpus/mldsa/genuine", s_sig, sizeof(s_sig));
}
