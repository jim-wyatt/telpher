# shellcheck shell=bash
# For test/update.sh and test/fuzz.sh, which `source` it: builds the ML-DSA-65
# check as the firmware has it (components/mldsa), and a signer for the tests
# (mldsa_signer.h), which the firmware doesn't have.
#   build_mldsa FOLDER COMPILER [FLAGS...]
# leaves the object files in FOLDER/verify and FOLDER/signer. Users of the
# headers need "${mldsa_inc[@]}".
mldsa_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
mldsa_inc=(-I"$mldsa_dir/components/mldsa/include" -I"$mldsa_dir/test")
build_mldsa() {
    local out="$1" c="$mldsa_dir/components/mldsa" job jobs=(); shift
    mkdir -p "$out/verify" "$out/signer"
    (cd "$out/verify" && "$@" -I"$c/include" -I"$c" -I"$c/mldsa" -c "$c/mldsa_verify.c" \
        "$c"/mldsa/src/*.c "$c"/mldsa/src/fips202/*.c) & jobs+=($!)
    (cd "$out/signer" && "$@" -DMLD_CONFIG_FILE='"mldsa_signer_config.h"' "${mldsa_inc[@]}" -I"$c/mldsa" \
        -c "$mldsa_dir/test/mldsa_signer.c" "$c"/mldsa/src/*.c "$c"/mldsa/src/fips202/*.c) & jobs+=($!)
    for job in "${jobs[@]}"; do wait "$job" || return 1; done
}
