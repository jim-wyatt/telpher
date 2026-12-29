/*
 * libFuzzer target: the ML-DSA-65 signature check (components/mldsa), with
 * signatures as a hostile server or network could send them. Built and run by
 * test/fuzz.sh. Key and message are always the same (test/mldsa_sample.h).
 *
 * The length says what the input is:
 *   up to 300 bytes  changes to the genuine signature, three bytes each: a
 *                    position (two bytes, high one first) and what to XOR
 *                    there. The length stays right and most of the signature
 *                    good, so this gets past the first checks.
 *   longer           the signature as it arrives, of any length.
 * Only the genuine signature may pass, and it must.
 */
#include <string.h>

#include "../mldsa_sample.h"

int LLVMFuzzerInitialize(int *argc, char ***argv)
{
    sample_load();
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const bool changes = size <= 300;
    const size_t len = changes ? MLDSA65_SIG_LEN : size;
    uint8_t *sig = malloc(len); // exactly as long, so that reading past its end is noticed
    if (!sig) return 0;
    memcpy(sig, changes ? s_sig : data, len);
    for (size_t i = 0; changes && i + 3 <= size; i += 3) {
        sig[(data[i] << 8 | data[i + 1]) % MLDSA65_SIG_LEN] ^= data[i + 2];
    }
    const bool genuine = len == MLDSA65_SIG_LEN && !memcmp(sig, s_sig, len);
    const bool ok = mldsa65_verify(sig, len, SAMPLE_MSG, strlen(SAMPLE_MSG), SAMPLE_CONTEXT,
                                   strlen(SAMPLE_CONTEXT), s_key, sizeof(s_key));
    if (ok != genuine) __builtin_trap();
    free(sig);
    return 0;
}
