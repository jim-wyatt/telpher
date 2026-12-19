/*
 * The secret keys (SSH and WireGuard, and a WireGuard preshared key if there
 * is one), if you like behind a passphrase.
 * No ESP-IDF in here, so test/vault.sh checks this on the PC.
 *
 * The code is in vault.c, whose header explains Argon2id and the encryption.
 * ssh.c and vpn.c read and write their key through secret_get() and
 * secret_set(); shell.c offers `passphrase` and `lock`. docs/how-it-works.md:
 * "Passphrase".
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

// Like setting_get() and setting_set() (board.c), for ssh/key, vpn/priv and
// vpn/psk only. Safe to call from any task.
secret_t secret_get(const char *ns, const char *key, char *out, size_t cap);
bool secret_set(const char *ns, const char *key, const char *value); // NULL: erase. False: locked, or not saved

typedef enum { VAULT_OFF, VAULT_LOCKED, VAULT_OPEN } vault_state_t; // OFF: no passphrase, the keys are readable
vault_state_t vault_state(void); // OPEN: there is a passphrase, and it was given
// There is a passphrase, but what is stored about it can't be read. LOCKED
// then, too, and nothing opens it: only vault_forget() gets out of this.
bool vault_damaged(void);
// For the status bar, which must never wait: is there a passphrase that wasn't
// given? While the vault is busy (setting a passphrase holds it for seconds),
// the answer of the last look. Decisions use vault_state().
bool vault_looks_locked(void);
// Lock again: the keys can only be had with the passphrase from now on. False:
// there is no passphrase, nothing changed. The WireGuard tunnel keeps its key.
bool vault_lock(void);
// After wrong guesses the next one has to wait (2 s, 4 s ... 60 s, also after a
// restart). Until then vault_unlock() says no without trying.
unsigned vault_wait_seconds(void);

#define PASSPHRASE_MIN 8
#define PASSPHRASE_ADVISED 12 // shorter ones are accepted, with a warning
#define PASSPHRASE_MAX 128
// These take three seconds: that is what makes guessing expensive.
// Call them from a task with time to spare (the shell), never from one that
// must answer quickly.
bool vault_unlock(const char *passphrase);  // also to check it while open. False: wrong
bool vault_protect(const char *passphrase); // set it, or change it while open
bool vault_off(void);                       // while open: store the keys readable again
bool vault_forget(void);                    // passphrase lost: delete the keys with it
