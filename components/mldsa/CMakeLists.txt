# mldsa-native (MIT): checks ML-DSA-65 signatures, in plain C. mldsa/ is a copy
# of theirs, unchanged; mldsa_verify.c and mldsa_native_config.h are ours (README.md).
# Nothing in main/ uses it yet (docs/design-update-pq.md, step 4), so the
# firmware's build leaves it out.
idf_component_register(SRCS mldsa_verify.c
                            mldsa/src/ct.c mldsa/src/debug.c mldsa/src/packing.c mldsa/src/poly.c
                            mldsa/src/poly_kl.c mldsa/src/polyvec.c mldsa/src/polyvec_lazy.c mldsa/src/sign.c
                            mldsa/src/fips202/fips202.c mldsa/src/fips202/fips202x4.c mldsa/src/fips202/keccakf1600.c
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS . mldsa)
