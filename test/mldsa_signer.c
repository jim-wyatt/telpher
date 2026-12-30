// See mldsa_signer.h. Built with MLD_CONFIG_FILE="mldsa_signer_config.h", as the
// library's files next to it are (test/mldsa_build.sh).
#include "mldsa_signer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mldsa_native.h"

_Static_assert(SIGNER_SECRET_LEN == MLDSA65_SECRETKEYBYTES, "private key length");

void signer_keys(uint8_t public_key[MLDSA65_KEY_LEN], uint8_t secret[SIGNER_SECRET_LEN],
                 const uint8_t seed[32])
{
    if (test_signer_keypair_internal(public_key, secret, seed) == 0) return;
    fprintf(stderr, "mldsa_signer: no key pair\n");
    exit(2);
}

void signer_sign(uint8_t sig[MLDSA65_SIG_LEN], const void *msg, size_t len, const char *context,
                 const uint8_t secret[SIGNER_SECRET_LEN])
{
    static const uint8_t rnd[MLDSA_RNDBYTES]; // zeros: FIPS 204's deterministic variant
    uint8_t before[2 + 255]; // 0 for plain ML-DSA, the context's length, the context
    const size_t n = strlen(context);
    if (n <= 255) {
        before[0] = 0;
        before[1] = (uint8_t)n;
        memcpy(before + 2, context, n);
        if (test_signer_signature_internal(sig, msg, len, before, 2 + n, rnd, secret, 0) == 0)
            return;
    }
    fprintf(stderr, "mldsa_signer: no signature\n");
    exit(2);
}
