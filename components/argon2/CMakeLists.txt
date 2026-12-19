# Argon2id, which turns a passphrase into a key (main/vault.c). The libsodium
# that comes with the WireGuard library leaves it out of its build, but does
# bring the source files: compile the ones that are missing.
# This file only points at those sources in managed_components/ (downloaded by
# the build); none of the C code is in this folder. Argon2id is a "memory-hard"
# key derivation: it needs a lot of memory for each guess, so that guessing
# passphrases is slow even on fast hardware (see "Passphrase" in
# docs/how-it-works.md).
idf_build_get_property(project PROJECT_DIR)
set(src "${project}/managed_components/esphome__libsodium/libsodium/src/libsodium")
set(with_pick "${src}/crypto_pwhash/argon2/argon2-core.c" "${src}/crypto_generichash/blake2b/ref/generichash_blake2b.c")

# libsodium frees Argon2's 16 MB work area without wiping it, and what a guess
# leaves there is derived from the passphrase. Its code can wipe it (a flag),
# but never asks for it: build a copy of argon2.c that does. Stops the build
# if the line to change isn't there any more (a newer libsodium).
file(READ "${src}/crypto_pwhash/argon2/argon2.c" argon2_text)
set(argon2_flags "context.flags     = ARGON2_DEFAULT_FLAGS;")
string(FIND "${argon2_text}" "${argon2_flags}" argon2_at)
if(argon2_at EQUAL -1)
    message(FATAL_ERROR "argon2: argon2.c has changed: where it sets context.flags has to be found again")
endif()
string(REPLACE "${argon2_flags}" "context.flags     = ARGON2_DEFAULT_FLAGS | ARGON2_FLAG_CLEAR_MEMORY;" argon2_text "${argon2_text}")
set(argon2_wiping "${CMAKE_CURRENT_BINARY_DIR}/argon2_wiping.c")
file(WRITE "${argon2_wiping}" "${argon2_text}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${src}/crypto_pwhash/argon2/argon2.c")

idf_component_register(
    SRCS ${with_pick}
         "${argon2_wiping}"
         "${src}/crypto_pwhash/argon2/argon2-encoding.c"
         "${src}/crypto_pwhash/argon2/argon2-fill-block-ref.c"
         "${src}/crypto_pwhash/argon2/blake2b-long.c"
         "${src}/crypto_pwhash/argon2/pwhash_argon2id.c"
         "${src}/crypto_generichash/blake2b/ref/blake2b-compress-ref.c"
         "${src}/crypto_generichash/blake2b/ref/blake2b-ref.c"
    REQUIRES esphome__libsodium
)
# argon2.c includes its neighbours with quotes; the copy is somewhere else
target_include_directories(${COMPONENT_LIB} PRIVATE "${src}/crypto_pwhash/argon2")
# Silences warnings in libsodium's code, which we don't change.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-unused-function -Wno-unknown-pragmas -Wno-unused-variable -Wno-type-limits)
# These two choose the fastest variant for a PC's processor. libsodium's build
# has empty stand-ins with the same names; here the plain C variant is the only one.
set_source_files_properties(${with_pick} PROPERTIES COMPILE_DEFINITIONS
    "_crypto_pwhash_argon2_pick_best_implementation=argon2_pick_unused;_crypto_generichash_blake2b_pick_best_implementation=blake2b_pick_unused")
