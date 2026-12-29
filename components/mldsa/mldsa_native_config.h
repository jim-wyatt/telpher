/*
 * Our settings for mldsa-native, in place of its own file of this name (which
 * explains every option:
 * https://github.com/pq-code-package/mldsa-native/blob/v2.1.0/mldsa/mldsa_native_config.h).
 * What is not set here is off: no assembly backends, the library's own SHA-3
 * code, working memory on the stack.
 */
#pragma once

// ML-DSA-65: the owner's choice in docs/design-update-pq.md. Another one means
// a new key on every Tab5.
#define MLD_CONFIG_PARAMETER_SET 65

// Checking signatures only. The Tab5 never makes a key or a signature, and
// without those the library needs no random numbers.
#define MLD_CONFIG_NO_KEYPAIR_API
#define MLD_CONFIG_NO_SIGN_API
#define MLD_CONFIG_NO_RANDOMIZED_API

// The start of every global name. Not the library's default, so that another
// copy (ESP-IDF brings one, switched off) can't be mistaken for this one.
#define MLD_CONFIG_NAMESPACE_PREFIX telpher_mldsa65

// Define MLD_CONFIG_REDUCE_RAM as well to get by with about 13 KB of stack
// instead of 46, more slowly. test/mldsa.sh tests both.
