/*
 * The two private keys (SSH and WireGuard), if you like behind a passphrase.
 * No ESP-IDF in here, so test/vault.sh checks this on the PC.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef enum {
    SECRET_OK,
    SECRET_NONE,   // there is none yet
    SECRET_LOCKED, // the passphrase is needed first
    SECRET_BAD,    // damaged
} secret_t;

// Like setting_get() and setting_set(), for ssh/key and vpn/priv only.
secret_t secret_get(const char *ns, const char *key, char *out, size_t cap);
bool secret_set(const char *ns, const char *key, const char *value); // NULL: erase. False: locked, or not saved

typedef enum { VAULT_OFF, VAULT_LOCKED, VAULT_OPEN } vault_state_t; // OFF: no passphrase, the keys are readable
vault_state_t vault_state(void);

#define PASSPHRASE_MIN 8
#define PASSPHRASE_MAX 128
// These take two seconds: that is what makes guessing expensive.
bool vault_unlock(const char *passphrase);  // also to check it while open. False: wrong
bool vault_protect(const char *passphrase); // set it, or change it while open
bool vault_off(void);                       // while open: store the keys readable again
bool vault_forget(void);                    // passphrase lost: delete the keys with it
