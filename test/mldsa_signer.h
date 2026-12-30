/*
 * Signs updates in the PC tests, as tools/publish.py does with openssl: the
 * second signature, ML-DSA-65. The firmware can't do this, it only checks.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "mldsa_verify.h"

#define SIGNER_SECRET_LEN 4032 // bytes: the private key, made from the seed

// The key pair of this seed: the same as `openssl genpkey -algorithm ML-DSA-65
// -pkeyopt hexseed:...` makes from it.
void signer_keys(uint8_t public_key[MLDSA65_KEY_LEN], uint8_t secret[SIGNER_SECRET_LEN],
                 const uint8_t seed[32]);
// Signs msg for this context (FIPS 204's plain ML-DSA). Always the same for the same input.
void signer_sign(uint8_t sig[MLDSA65_SIG_LEN], const void *msg, size_t len, const char *context,
                 const uint8_t secret[SIGNER_SECRET_LEN]);
