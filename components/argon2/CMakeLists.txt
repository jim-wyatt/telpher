# Argon2id, which turns a passphrase into a key (main/vault.c). The libsodium
# that comes with the WireGuard library leaves it out of its build, but does
# bring the source files: compile the ones that are missing.
idf_build_get_property(project PROJECT_DIR)
set(src "${project}/managed_components/esphome__libsodium/libsodium/src/libsodium")
set(with_pick "${src}/crypto_pwhash/argon2/argon2-core.c" "${src}/crypto_generichash/blake2b/ref/generichash_blake2b.c")
idf_component_register(
    SRCS ${with_pick}
         "${src}/crypto_pwhash/argon2/argon2.c"
         "${src}/crypto_pwhash/argon2/argon2-encoding.c"
         "${src}/crypto_pwhash/argon2/argon2-fill-block-ref.c"
         "${src}/crypto_pwhash/argon2/blake2b-long.c"
         "${src}/crypto_pwhash/argon2/pwhash_argon2id.c"
         "${src}/crypto_generichash/blake2b/ref/blake2b-compress-ref.c"
         "${src}/crypto_generichash/blake2b/ref/blake2b-ref.c"
    REQUIRES esphome__libsodium
)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-unused-function -Wno-unknown-pragmas -Wno-unused-variable -Wno-type-limits)
# These two choose the fastest variant for a PC's processor. libsodium's build
# has empty stand-ins with the same names; here the plain C variant is the only one.
set_source_files_properties(${with_pick} PROPERTIES COMPILE_DEFINITIONS
    "_crypto_pwhash_argon2_pick_best_implementation=argon2_pick_unused;_crypto_generichash_blake2b_pick_best_implementation=blake2b_pick_unused")
