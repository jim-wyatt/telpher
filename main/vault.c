/*
 * Keeps this board's private keys encrypted in flash, so that somebody who
 * finds or takes the Tab5 can't read them out with a USB cable.
 *
 *   passphrase --Argon2id--> key --opens--> data key --opens--> the secrets
 *
 * Argon2id turns a passphrase into a key. It is slow on purpose and needs a lot
 * of memory, so each guess costs an attacker real time and money too. A random
 * "salt" stored with it makes the same passphrase give another key on another
 * Tab5, so nothing can be worked out in advance.
 *
 * ChaCha20-Poly1305 encrypts, and adds a 16-byte tag that proves nothing was
 * changed: the wrong key, or a single flipped bit, and opening fails instead of
 * giving garbage. Each sealing uses a new random "nonce" (number used once),
 * stored in front of the encrypted text.
 *
 * The data key is random and never changes while there is a passphrase. A new
 * passphrase therefore replaces one setting only, and there is no moment at
 * which a power cut could lose the keys.
 *
 * Settings, in NVS namespace "vault" (NVS is ESP-IDF's key-value store in a
 * flash partition of its own; board.c has setting_get() and setting_set()):
 *   lock       the data key, encrypted, and how to get from the passphrase to it.
 *              If it exists, there is a passphrase: also if it can't be read.
 *   fails      wrong guesses since the last right one, for the waiting time
 *   off        only while `passphrase off` runs: the data key, readable. From
 *              that one write on there is no passphrase, and a start that finds
 *              it finishes the job (settle()).
 *   on         only while `passphrase set` runs: "the secrets are all sealed, their
 *              readable copies may go". A start that finds it next to a lock
 *              deletes them (settle()); without a lock it means nothing.
 *   ssh.key, vpn.priv, vpn.psk   the secrets, encrypted
 * Without a passphrase they are where they always were: ssh/key, vpn/priv and
 * vpn/psk (the WireGuard preshared key, if there is one).
 *
 * Both tasks that need a secret (shell, vpn) come through here: s_mutex.
 * (A task is a FreeRTOS thread. A mutex lets only one task at a time past
 * pthread_mutex_lock(); ESP-IDF offers the POSIX pthread calls on top of
 * FreeRTOS, and they work on the PC too, for the test.)
 *
 * Works with: vault.h (the interface), board.c (the settings store), ssh.c and
 * vpn.c (the secrets), shell.c (the `passphrase` and `lock` commands).
 * test/vault.sh builds this file on the PC. docs/how-it-works.md:
 * "Passphrase".
 */
#include "vault.h"

#include <pthread.h>
#include <sodium.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app.h"

// What one guess costs. An attacker has faster computers, but not so much
// faster memory: the more of it a guess has to fill, the better. The Tab5 has
// 32 MB of PSRAM in all, and the screen, Wi-Fi and SSH need theirs, so more
// than 16 MB can't be had: the passes are what can still be raised. Three of
// them take the Tab5 about 3.3 seconds (two took 2.2; 8 MB and 3 passes: 1.6).
// (PSRAM is the large, slower RAM chip next to the processor; the chip's own
// RAM is well under 1 MB. ESP-IDF puts big allocations like this one there.)
// The lock keeps format number 1, and an older version of this app, which
// accepts up to 10 passes, can still read it: going back after an update must
// not leave the keys locked for good.
#define LOCK_MEM_MB 16
#define LOCK_PASSES 3

// After a wrong passphrase the next guess has to wait: 2 s, 4 s, 8 s ... 60 s.
// The count is kept in flash so that restarting doesn't start over.
#define WAIT_MAX_S 60
#define FAILS_MAX  100

#ifndef VAULT_NOW // the PC test sets its own clock
#define VAULT_NOW() ((int64_t)now_seconds())
static int64_t now_seconds(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec;
}
#endif

// Sizes in bytes, from libsodium: nonce 12, tag 16, key 32.
#define NONCE crypto_aead_chacha20poly1305_ietf_NPUBBYTES
#define TAG   crypto_aead_chacha20poly1305_ietf_ABYTES
#define KEY   crypto_aead_chacha20poly1305_ietf_KEYBYTES
#define SECRET_MAX 700 // the longest is the SSH key, about 400

static const struct {
    const char *ns, *key;
} SECRETS[] = {{"ssh", "key"}, {"vpn", "priv"}, {"vpn", "psk"}};
#define N_SECRETS (sizeof(SECRETS) / sizeof(SECRETS[0]))

// The stored "lock": how the passphrase was stretched (format, passes, memory,
// salt), then the data key sealed with the result. The fields in front of
// `sealed` are also sealed in as `about`, so changing them breaks the seal.
typedef struct {
    uint8_t version, passes, mem_mb, zero;
    uint8_t salt[crypto_pwhash_argon2id_SALTBYTES];
    uint8_t sealed[NONCE + KEY + TAG];
} lock_t;
#define LOCK_HEADER offsetof(lock_t, sealed)

static pthread_mutex_t s_mutex = PTHREAD_MUTEX_INITIALIZER;
static bool s_open;             // the data key is in RAM: secrets can be read
static uint8_t s_data_key[KEY]; // valid only while s_open
static bool s_settled;          // looked for a `passphrase off` or `set` that a power cut stopped

/* ---- Encryption ---------------------------------------------------------------- */
// `about` says what it is: a sealed text only opens as what it was made for.
static void seal(const uint8_t key[KEY], const void *about, size_t about_len, const void *in, size_t n, uint8_t *out)
{
    randombytes_buf(out, NONCE);
    crypto_aead_chacha20poly1305_ietf_encrypt(out + NONCE, NULL, in, n, about, about_len, NULL, out, key);
}

// False if the key is wrong or anything was changed; out is then not to be used.
static bool unseal(const uint8_t key[KEY], const void *about, size_t about_len, const uint8_t *in, size_t n, void *out)
{
    return n >= NONCE + TAG &&
           crypto_aead_chacha20poly1305_ietf_decrypt(out, NULL, NULL, in + NONCE, n - NONCE, about, about_len, in, key) == 0;
}

// Argon2id: passphrase and salt -> key. This is the slow part, seconds.
static bool stretch(const char *passphrase, const lock_t *l, uint8_t key[KEY])
{
    return crypto_pwhash_argon2id(key, KEY, passphrase, strlen(passphrase), l->salt, l->passes, (size_t)l->mem_mb << 20,
                                  crypto_pwhash_argon2id_ALG_ARGON2ID13) == 0; // fails without enough memory
}

/* ---- What is stored -------------------------------------------------------------- */
// Settings hold text, so binary data is stored in base64. The limits on passes
// and memory keep a damaged or planted lock from asking for the impossible.
static bool read_lock(lock_t *l)
{
    char b64[sodium_base64_ENCODED_LEN(sizeof(lock_t), sodium_base64_VARIANT_ORIGINAL)];
    size_t n = 0;
    return setting_get("vault", "lock", b64, sizeof(b64)) &&
           sodium_base642bin((uint8_t *)l, sizeof(*l), b64, strlen(b64), NULL, &n, NULL, sodium_base64_VARIANT_ORIGINAL) == 0 &&
           n == sizeof(*l) && l->version == 1 && l->passes >= 1 && l->passes <= 10 && l->mem_mb >= 1 && l->mem_mb <= 16;
}

// Is there a passphrase? Also if what is stored is damaged: that must never
// look like "there is none", or new keys would be stored readable.
static bool locked_away(void) { return setting_exists("vault", "lock"); }

static bool lock_damaged(void) // there is one, and it can't be read
{
    lock_t l;
    return locked_away() && !read_lock(&l);
}

static void name_of(const char *ns, const char *key, char out[16]) { snprintf(out, 16, "%s.%s", ns, key); }

// Seals one secret with the data key under "vault/<ns>.<key>". Its own name is
// sealed in, so the SSH key can't be swapped in for the WireGuard key.
static bool store(const uint8_t data_key[KEY], const char *ns, const char *key, const char *value)
{
    static uint8_t raw[NONCE + SECRET_MAX + TAG];
    static char b64[sodium_base64_ENCODED_LEN(sizeof(raw), sodium_base64_VARIANT_ORIGINAL)];
    char name[16];
    const size_t n = strlen(value);
    if (n > SECRET_MAX) return false;
    name_of(ns, key, name);
    seal(data_key, name, strlen(name), value, n, raw);
    sodium_bin2base64(b64, sizeof(b64), raw, NONCE + n + TAG, sodium_base64_VARIANT_ORIGINAL);
    return setting_set("vault", name, b64);
}

// A secret setting_get() could not read. Only "none" if there is none: one it
// can't read (flash trouble, too long) is damaged, or the caller would take it
// for missing and make a new key in its place, which servers don't know.
static secret_t missing(const char *ns, const char *key)
{
    return setting_exists(ns, key) ? SECRET_BAD : SECRET_NONE;
}

// The other way: reads and opens what store() wrote.
static secret_t fetch(const uint8_t data_key[KEY], const char *ns, const char *key, char *out, size_t cap)
{
    static uint8_t raw[NONCE + SECRET_MAX + TAG];
    static char b64[sodium_base64_ENCODED_LEN(sizeof(raw), sodium_base64_VARIANT_ORIGINAL)];
    char name[16];
    size_t n = 0;
    out[0] = '\0';
    name_of(ns, key, name);
    if (!setting_get("vault", name, b64, sizeof(b64))) return missing("vault", name);
    if (sodium_base642bin(raw, sizeof(raw), b64, strlen(b64), NULL, &n, NULL, sodium_base64_VARIANT_ORIGINAL) != 0 ||
        n < NONCE + TAG || n - NONCE - TAG >= cap || !unseal(data_key, name, strlen(name), raw, n, out)) {
        out[0] = '\0';
        return SECRET_BAD;
    }
    out[n - NONCE - TAG] = '\0';
    return SECRET_OK;
}

// Makes a new lock for this passphrase: new salt, today's cost, the same
// data key. sodium_memzero() wipes the key: a plain memset() before a variable
// goes out of use may be left out by the compiler.
static bool write_lock(const char *passphrase, const uint8_t data_key[KEY])
{
    lock_t l = {.version = 1, .passes = LOCK_PASSES, .mem_mb = LOCK_MEM_MB};
    uint8_t key[KEY];
    char b64[sodium_base64_ENCODED_LEN(sizeof(lock_t), sodium_base64_VARIANT_ORIGINAL)];
    randombytes_buf(l.salt, sizeof(l.salt));
    if (!stretch(passphrase, &l, key)) return false;
    seal(key, &l, LOCK_HEADER, data_key, KEY, l.sealed);
    sodium_memzero(key, sizeof(key));
    sodium_bin2base64(b64, sizeof(b64), (uint8_t *)&l, sizeof(l), sodium_base64_VARIANT_ORIGINAL);
    return setting_set("vault", "lock", b64);
}

static bool s_timed;         // s_not_before was set from what is in flash
static int64_t s_not_before; // no guess before this time (seconds since start)

static unsigned fails_stored(void)
{
    char t[12];
    return setting_get("vault", "fails", t, sizeof(t)) ? (unsigned)atoi(t) : 0;
}

static bool fails_store(unsigned n)
{
    char t[12];
    snprintf(t, sizeof(t), "%u", n);
    return setting_set("vault", "fails", n ? t : NULL);
}

// Deletes the readable data key of a `passphrase off`, if there is one.
static bool forget_off(void)
{
    return !setting_exists("vault", "off") || setting_set("vault", "off", NULL);
}

// The same for the note of a `passphrase set`.
static bool forget_on(void)
{
    return !setting_exists("vault", "on") || setting_set("vault", "on", NULL);
}

// Readable copies have no place next to a passphrase. They are there when it
// has just been set, or when an older version of this app, which knows nothing
// of all this, has run and made itself new keys.
// The data key itself, from a `passphrase off` that failed, goes last: until
// then a restart can still finish what was begun.
static bool remove_readable(const uint8_t data_key[KEY])
{
    static char value[SECRET_MAX + 1], there[SECRET_MAX + 1];
    bool ok = true;
    for (size_t i = 0; i < N_SECRETS; i++) {
        const char *ns = SECRETS[i].ns, *key = SECRETS[i].key;
        if (!setting_get(ns, key, value, sizeof(value))) continue;
        // Only delete it once there is an encrypted one that opens.
        const bool have = fetch(data_key, ns, key, there, sizeof(there)) == SECRET_OK || store(data_key, ns, key, value);
        ok = have && setting_set(ns, key, NULL) && ok;
    }
    for (size_t i = 0; i < N_SECRETS; i++) setting_purge(SECRETS[i].ns);
    sodium_memzero(value, sizeof(value));
    sodium_memzero(there, sizeof(there));
    return ok && forget_off() && forget_on();
}

// The same after a power cut in `passphrase set`, when nobody has typed the
// passphrase yet: without the data key it can't be seen whether a sealed copy
// opens. It needn't: vault_protect() opened them all before it wrote "on".
static void finish_set(void)
{
    bool ok = true;
    if (locked_away()) {
        for (size_t i = 0; i < N_SECRETS; i++) {
            char name[16];
            name_of(SECRETS[i].ns, SECRETS[i].key, name);
            // One that is not sealed is not from then: the only copy
            if (setting_exists(SECRETS[i].ns, SECRETS[i].key) && setting_exists("vault", name))
                ok = setting_set(SECRETS[i].ns, SECRETS[i].key, NULL) && ok;
        }
        for (size_t i = 0; i < N_SECRETS; i++)
            setting_purge(SECRETS[i].ns);
    }
    if (ok) forget_on(); // else the next start tries again
}

/* ---- Taking the passphrase away ---------------------------------------------------- */
// The passphrase goes, and with it everything sealed. The caller holds s_mutex.
static bool drop_lock(void)
{
    bool ok = setting_set("vault", "lock", NULL); // first: without it the rest is unreadable anyway
    if (!ok) return false;
    for (size_t i = 0; i < N_SECRETS; i++) {
        char name[16];
        name_of(SECRETS[i].ns, SECRETS[i].key, name);
        ok = setting_set("vault", name, NULL) && ok;
    }
    ok = forget_off() && ok;
    s_open = false;
    sodium_memzero(s_data_key, sizeof(s_data_key));
    fails_store(0); // there is nothing left to guess
    s_not_before = 0;
    return ok;
}

// Does this data key open every secret there is?
static bool opens_all(const uint8_t data_key[KEY])
{
    static char value[SECRET_MAX + 1];
    bool ok = true;
    for (size_t i = 0; ok && i < N_SECRETS; i++)
        ok = fetch(data_key, SECRETS[i].ns, SECRETS[i].key, value, sizeof(value)) != SECRET_BAD;
    sodium_memzero(value, sizeof(value));
    return ok;
}

// Copies the secrets back to where they are readable, then drops the lock.
// "vault/off" is written already, so a power cut in here leaves no passphrase
// that seems to protect readable keys: the next start goes on from it. If it
// fails with the lock still there, the readable copies must go again.
static bool take_off(const uint8_t data_key[KEY])
{
    static char value[SECRET_MAX + 1];
    bool ok = true;
    for (size_t i = 0; ok && i < N_SECRETS; i++) {
        const secret_t r = fetch(data_key, SECRETS[i].ns, SECRETS[i].key, value, sizeof(value));
        ok = r == SECRET_NONE ||
             (r == SECRET_OK && setting_set(SECRETS[i].ns, SECRETS[i].key, value));
    }
    sodium_memzero(value, sizeof(value));
    ok = ok && drop_lock();
    if (!ok && locked_away()) remove_readable(data_key);
    return ok;
}

// Once after a start: finishes a `passphrase off` that a power cut stopped.
// (And then a `passphrase set`: an "off" next to its "on" is the later one.)
// Only with a data key that opens what is sealed: with any other one the
// secrets would be lost, so then it is just deleted, and the lock stays.
static void settle(void)
{
    char b64[sodium_base64_ENCODED_LEN(KEY, sodium_base64_VARIANT_ORIGINAL)];
    uint8_t data_key[KEY];
    size_t n = 0;
    if (!setting_exists("vault", "off")) {
        if (setting_exists("vault", "on")) finish_set();
        return;
    }
    if (locked_away() && setting_get("vault", "off", b64, sizeof(b64)) &&
        sodium_base642bin(data_key, KEY, b64, strlen(b64), NULL, &n, NULL,
                          sodium_base64_VARIANT_ORIGINAL) == 0 &&
        n == KEY && opens_all(data_key))
        take_off(data_key);
    else
        forget_off();
    sodium_memzero(data_key, sizeof(data_key));
    sodium_memzero(b64, sizeof(b64));
    if (setting_exists("vault", "on")) finish_set();
}

// Takes s_mutex. Every way in uses this, except vault_looks_locked(), which must never wait.
static void enter(void)
{
    pthread_mutex_lock(&s_mutex);
    if (s_settled) return;
    s_settled = true;
    settle();
}

/* ---- Secrets ----------------------------------------------------------------------- */
// Without a passphrase these are plain settings; with one, they go through the
// data key, and nothing can be read or written while it is locked.
secret_t secret_get(const char *ns, const char *key, char *out, size_t cap)
{
    enter();
    out[0] = '\0';
    secret_t r;
    if (!locked_away())
        r = setting_get(ns, key, out, cap) ? SECRET_OK : missing(ns, key);
    else if (s_open)
        r = fetch(s_data_key, ns, key, out, cap);
    else
        r = lock_damaged() ? SECRET_BAD : SECRET_LOCKED;
    pthread_mutex_unlock(&s_mutex);
    return r;
}

bool secret_set(const char *ns, const char *key, const char *value)
{
    char name[16];
    name_of(ns, key, name);
    enter();
    const bool ok = !locked_away() ? setting_set(ns, key, value)
                    : !s_open      ? false
                    : value        ? store(s_data_key, ns, key, value)
                                   : setting_set("vault", name, NULL);
    pthread_mutex_unlock(&s_mutex);
    return ok;
}

/* ---- The passphrase ------------------------------------------------------------------- */
vault_state_t vault_state(void)
{
    enter();
    const vault_state_t r = !locked_away() ? VAULT_OFF : s_open ? VAULT_OPEN : VAULT_LOCKED;
    pthread_mutex_unlock(&s_mutex);
    return r;
}

bool vault_damaged(void)
{
    enter();
    const bool r = lock_damaged();
    pthread_mutex_unlock(&s_mutex);
    return r;
}

bool vault_looks_locked(void)
{
    static volatile bool last;
    if (pthread_mutex_trylock(&s_mutex) != 0) return last;
    last = locked_away() && !s_open;
    pthread_mutex_unlock(&s_mutex);
    return last;
}

bool vault_lock(void)
{
    enter();
    const bool has = locked_away();
    s_open = false;
    sodium_memzero(s_data_key, sizeof(s_data_key)); // the only copy of it in RAM
    pthread_mutex_unlock(&s_mutex);
    return has;
}

/* ---- Wrong guesses ------------------------------------------------------------- */
// Doubles with each wrong guess, up to WAIT_MAX_S.
static unsigned wait_after(unsigned fails)
{
    return fails == 0 ? 0 : fails > 5 ? WAIT_MAX_S : 1U << fails; // 2, 4, 8, 16, 32, 60
}

// Can a guess be counted? With the settings memory full it can't, and then a
// restart would forget it. NVS doesn't write a value that is there already, so
// this has to be another one; the right one comes back at once.
static bool can_count(unsigned fails)
{
    return fails_store(fails + 1) && fails_store(fails);
}

unsigned vault_wait_seconds(void)
{
    enter();
    if (!s_timed) { // after a restart the wait starts again: switching it off and on gains nothing
        s_timed = true;
        const unsigned f = fails_stored();
        // Guesses that can't be counted: the longest wait after every start
        // instead. Refusing them would lock out the owner, who may need the
        // passphrase to make room.
        const unsigned w = !locked_away() || can_count(f) ? wait_after(f) : WAIT_MAX_S;
        s_not_before = w ? VAULT_NOW() + w : 0;
    }
    const int64_t left = s_not_before - VAULT_NOW();
    pthread_mutex_unlock(&s_mutex);
    return left > 0 ? (unsigned)left : 0;
}

bool vault_unlock(const char *passphrase)
{
    lock_t l;
    uint8_t key[KEY], data_key[KEY];
    if (vault_wait_seconds() || !read_lock(&l)) return false;
    // Counted before it is checked, so that pulling the plug in the middle
    // doesn't make a guess free.
    unsigned fails = fails_stored();
    if (fails < FAILS_MAX) fails++;
    if (!fails_store(fails))
        fails = FAILS_MAX; // not counted in flash: the longest wait, see vault_wait_seconds()
    // Not under the mutex: it takes a while, and the vpn task needn't wait.
    const bool ok = stretch(passphrase, &l, key) && unseal(key, &l, LOCK_HEADER, l.sealed, sizeof(l.sealed), data_key);
    pthread_mutex_lock(&s_mutex);
    if (ok) {
        fails_store(0);
        s_not_before = 0;
        remove_readable(data_key);
        memcpy(s_data_key, data_key, KEY);
        s_open = true;
        // A lock made by an earlier version is weaker than what a new one gets
        if (l.passes < LOCK_PASSES) write_lock(passphrase, data_key);
    } else {
        s_not_before = VAULT_NOW() + wait_after(fails);
    }
    pthread_mutex_unlock(&s_mutex);
    sodium_memzero(key, sizeof(key));
    sodium_memzero(data_key, sizeof(data_key));
    return ok;
}

// No passphrase yet: make a data key, seal the secrets with it, then write the
// lock, and only then delete the readable copies. "on" is written just before
// the lock, so that a power cut between the two leaves no readable key behind a
// passphrase for longer than until the next start. Already one: write a new
// lock for the same data key, the secrets stay as they are.
bool vault_protect(const char *passphrase)
{
    const size_t len = strlen(passphrase);
    if (len < PASSPHRASE_MIN || len > PASSPHRASE_MAX) return false;
    static char value[SECRET_MAX + 1];
    bool ok = true;
    enter();
    if (locked_away()) {
        ok = s_open && write_lock(passphrase, s_data_key);
    } else {
        // A data key left by a `passphrase off` is not this one: next to the
        // new lock it would only be in the way at the next start.
        ok = forget_off();
        crypto_aead_chacha20poly1305_ietf_keygen(s_data_key);
        for (size_t i = 0; ok && i < N_SECRETS; i++) {
            char name[16];
            name_of(SECRETS[i].ns, SECRETS[i].key, name);
            // An encrypted one may be left over from an earlier passphrase: nothing can open it any more.
            ok = setting_get(SECRETS[i].ns, SECRETS[i].key, value, sizeof(value)) ? store(s_data_key, SECRETS[i].ns, SECRETS[i].key, value)
                                                                                 : setting_set("vault", name, NULL);
        }
        sodium_memzero(value, sizeof(value));
        ok = ok && opens_all(s_data_key) && setting_set("vault", "on", "1");
        // From here on the encrypted ones count. A power cut before this changes nothing.
        s_open = ok = ok && write_lock(passphrase, s_data_key);
        if (ok) {
            ok = remove_readable(s_data_key);
        } else {
            forget_on();
            sodium_memzero(s_data_key, sizeof(s_data_key));
        }
    }
    pthread_mutex_unlock(&s_mutex);
    return ok;
}

// One write decides: before it nothing has changed, after it there is no
// passphrase any more, even if the power goes before take_off() is through.
bool vault_off(void)
{
    char b64[sodium_base64_ENCODED_LEN(KEY, sodium_base64_VARIANT_ORIGINAL)];
    enter();
    bool ok = locked_away() && s_open && opens_all(s_data_key);
    if (ok) {
        uint8_t data_key[KEY]; // drop_lock() wipes s_data_key
        memcpy(data_key, s_data_key, KEY);
        sodium_bin2base64(b64, sizeof(b64), data_key, KEY, sodium_base64_VARIANT_ORIGINAL);
        ok = setting_set("vault", "off", b64) && take_off(data_key);
        sodium_memzero(data_key, sizeof(data_key));
        sodium_memzero(b64, sizeof(b64));
    }
    pthread_mutex_unlock(&s_mutex);
    return ok;
}

bool vault_forget(void)
{
    enter();
    bool ok = true;
    // Readable ones first (from an older version of this app): after the lock,
    // a power cut in between would leave them to whoever only forgot it.
    for (size_t i = 0; i < N_SECRETS; i++)
        ok = setting_set(SECRETS[i].ns, SECRETS[i].key, NULL) && ok;
    ok = ok && drop_lock();
    pthread_mutex_unlock(&s_mutex);
    return ok;
}
