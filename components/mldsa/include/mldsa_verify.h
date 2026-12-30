/*
 * Is an ML-DSA-65 signature genuine? ML-DSA (FIPS 204) is a signature that a
 * quantum computer is not known to be able to forge; updates carry one
 * next to the Ed25519 one (docs/design-update-pq.md).
 * No ESP-IDF in here, so test/mldsa.sh checks this on the PC.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MLDSA65_KEY_LEN 1952 // bytes: a public key
#define MLDSA65_SIG_LEN 3309 // bytes: a signature

// True only if sig is what the owner of public_key made for exactly this message
// and this context (FIPS 204's plain ML-DSA, not the pre-hashed kind). The
// context, 0 to 255 bytes, says what the signature is for, so that one made for
// something else doesn't count. False for any other length of sig, public_key
// or context, and for a missing one (NULL).
// Takes about 46 KB of stack and 15 ms on the Tab5, no heap.
bool mldsa65_verify(const uint8_t *sig, size_t sig_len, const void *msg, size_t msg_len,
                    const void *context, size_t context_len, const uint8_t *public_key,
                    size_t key_len);
