/*
 * The one function the app sees of mldsa-native (mldsa/, not our code). The
 * library takes plain pointers and trusts that enough bytes are behind them,
 * and it answers with one of several error codes; here the lengths are checked
 * and the answer is yes or no.
 */
#include "mldsa_verify.h"

#include "mldsa_native.h"

// The library must be built for the sizes that callers are told
_Static_assert(MLD_CONFIG_PARAMETER_SET == 65, "mldsa_native_config.h: not ML-DSA-65");
_Static_assert(MLDSA65_KEY_LEN == MLDSA65_PUBLICKEYBYTES, "public key length");
_Static_assert(MLDSA65_SIG_LEN == MLDSA65_BYTES, "signature length");

bool mldsa65_verify(const uint8_t *sig, size_t sig_len, const void *msg, size_t msg_len,
                    const void *context, size_t context_len, const uint8_t *public_key,
                    size_t key_len)
{
    if (!sig || sig_len != MLDSA65_SIG_LEN) return false;
    if (!public_key || key_len != MLDSA65_KEY_LEN) return false;
    if ((!msg && msg_len) || (!context && context_len) || context_len > 255) return false;
    // The name comes from MLD_CONFIG_NAMESPACE_PREFIX in mldsa_native_config.h
    return telpher_mldsa65_verify(sig, msg, msg_len, context, context_len, public_key) == 0;
}
