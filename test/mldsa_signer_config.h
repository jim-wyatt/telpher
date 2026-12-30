/*
 * Settings for a second copy of mldsa-native that can also make keys and
 * signatures, for the PC tests only (test/mldsa_signer.c). The firmware's
 * settings are components/mldsa/mldsa_native_config.h: that one can only check.
 * Its global names start differently, so both fit into one program.
 */
#pragma once

#define MLD_CONFIG_PARAMETER_SET     65
#define MLD_CONFIG_NO_RANDOMIZED_API // the seed comes from the caller: the same signature every time
#define MLD_CONFIG_NAMESPACE_PREFIX  test_signer
