/*
 * libFuzzer target: what the vault (main/vault.c) reads back from flash.
 * Built and run by test/fuzz.sh.
 *
 * Whoever has the Tab5 in hand can rewrite its flash: the lock, the sealed
 * keys, the count of wrong guesses, and readable keys next to them. None of
 * that may open the vault without the passphrase, hand out a key that was
 * not sealed under its own name with the data key, read outside a buffer,
 * or look like "no key" while one is stored (a new key would replace it).
 *
 * Each input starts from a vault with a passphrase (PASS[0]) and both keys in it,
 * then plays steps. Each step is a byte, its value modulo 9 says what it is,
 * and it takes what else it needs from the bytes after it:
 *   0  write any text into one of the settings, or erase it
 *   1  a lock of any bytes, in base64 as vault.c stores it
 *   2  a lock sealed with a passphrase and the data key, with any version, cost and
 *      salt: what the fields after the seal's check do with what it lets in
 *   3  a key of any length sealed with the data key, under its own name or
 *      the other key's
 *   4  vault_unlock() with either passphrase
 *   5  secret_get() into a buffer of any size, and the state calls
 *   6  time passes (the waiting time after wrong guesses), or a restart, also one
 *      that finds the data key of a `passphrase off` a power cut stopped
 *   7  vault_lock(), vault_off(), vault_forget(), vault_protect(), secret_set()
 *   8  the flash is full from the next write on, or no longer
 * Argon2id is replaced by a quick hash of the same inputs: it is not what is
 * tested, and seconds per guess would leave the fuzzer nothing to do.
 */
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "vault.h"

// Two passphrases: the vault starts with A, and vault_protect() may change it to either.
static const char *const PASS[2] = {"correct horse battery", "correct horse battery!"};
#define PEM \
    "-----BEGIN OPENSSH PRIVATE KEY-----\nc2VjcmV0LXNzaA==\n-----END OPENSSH PRIVATE KEY-----\n"
#define WG "d2lyZWd1YXJkLXNlY3JldC0wMTIzNDU2Nzg5MDEyMzQ="

/* ---- Settings in memory, as NVS keeps them ------------------------------------ */
#define SLOTS 16
static struct {
    char ns[16], key[16], value[1200];
} s_set[SLOTS];
static bool s_full; // the flash takes no more writes

static int slot(const char *ns, const char *key)
{
    for (int i = 0; i < SLOTS; i++)
        if (s_set[i].ns[0] && !strcmp(s_set[i].ns, ns) && !strcmp(s_set[i].key, key)) return i;
    return -1;
}
static const char *value_of(const char *ns, const char *key) // NULL: none
{
    const int i = slot(ns, key);
    return i < 0 ? NULL : s_set[i].value;
}
// What this file writes: not vault.c's doing, so not genuine.
static void put(const char *ns, const char *key, const char *value)
{
    int i = slot(ns, key);
    if (!value) {
        if (i >= 0) memset(&s_set[i], 0, sizeof(s_set[i]));
        return;
    }
    for (int j = 0; i < 0 && j < SLOTS; j++)
        if (!s_set[j].ns[0]) i = j;
    if (i < 0) return;
    snprintf(s_set[i].ns, sizeof(s_set[i].ns), "%s", ns);
    snprintf(s_set[i].key, sizeof(s_set[i].key), "%s", key);
    snprintf(s_set[i].value, sizeof(s_set[i].value), "%s", value);
}

// Every lock and sealed key that vault.c wrote, or this file sealed properly:
// only these may ever open. "vault/ssh.key", "vault/vpn.priv", and "vault/lock 0"
// or "vault/lock 1": which passphrase it was sealed with.
static int s_pass_given = -1; // the passphrase vault.c was called with, for the locks it writes
#define GENUINE 64
static struct {
    char name[16], value[1200];
} s_genuine[GENUINE];
static int s_ngenuine;
static void genuine(const char *name, const char *value)
{
    const int i = s_ngenuine++ % GENUINE;
    snprintf(s_genuine[i].name, sizeof(s_genuine[i].name), "%s", name);
    snprintf(s_genuine[i].value, sizeof(s_genuine[i].value), "%s", value);
}
static bool is_genuine(const char *name, const char *value)
{
    for (int i = 0; i < GENUINE && i < s_ngenuine; i++)
        if (!strcmp(s_genuine[i].name, name) && !strcmp(s_genuine[i].value, value)) return true;
    return false;
}

bool setting_get(const char *ns, const char *key, char *out, size_t cap)
{
    const char *v = value_of(ns, key);
    out[0] = '\0';
    if (!v || strlen(v) >= cap) return false; // too long: not read at all
    strcpy(out, v);
    return true;
}
bool setting_exists(const char *ns, const char *key)
{
    return value_of(ns, key) != NULL;
}
bool setting_set(const char *ns, const char *key, const char *value)
{
    if (strlen(ns) > 15 || strlen(key) > 15) __builtin_trap(); // NVS's limit
    if (s_full) return false;
    if (value && strlen(value) >= sizeof(s_set[0].value)) return false;
    put(ns, key, value);
    if (value && !strcmp(ns, "vault") && strcmp(key, "fails") && strcmp(key, "off")) {
        char name[40];
        if (!strcmp(key, "lock") && s_pass_given < 0)
            __builtin_trap(); // a lock, but without a passphrase
        snprintf(name, sizeof(name), "vault/%s", key);
        if (!strcmp(key, "lock")) snprintf(name, sizeof(name), "vault/lock %d", s_pass_given);
        genuine(name, value);
    }
    return slot(ns, key) >= 0 || !value;
}
void setting_purge(const char *ns)
{
}

/* ---- vault.c, with its clock, its randomness and Argon2 replaced ---------------- */
static int64_t s_now;
static uint64_t s_random; // deterministic, so that a crash repeats from its input
static void fuzz_random(void *buf, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        s_random = s_random * 6364136223846793005ull + 1442695040888963407ull;
        ((uint8_t *)buf)[i] = s_random >> 56;
    }
}
static void fuzz_keygen(unsigned char *k)
{
    fuzz_random(k, crypto_aead_chacha20poly1305_ietf_KEYBYTES);
}
// The same inputs as Argon2id, so that another salt or cost gives another key.
static int fuzz_stretch(unsigned char *out, unsigned long long outlen, const char *pass,
                        unsigned long long passlen, const unsigned char *salt,
                        unsigned long long passes, size_t mem, int alg)
{
    crypto_generichash_state h;
    crypto_generichash_init(&h, NULL, 0, outlen);
    crypto_generichash_update(&h, (const uint8_t *)pass, passlen);
    crypto_generichash_update(&h, salt, crypto_pwhash_argon2id_SALTBYTES);
    const unsigned long long cost[3] = {passes, mem, (unsigned long long)alg};
    crypto_generichash_update(&h, (const uint8_t *)cost, sizeof(cost));
    return crypto_generichash_final(&h, out, outlen);
}
#define VAULT_NOW()                              s_now
#define randombytes_buf                          fuzz_random
#define crypto_aead_chacha20poly1305_ietf_keygen fuzz_keygen
#define crypto_pwhash_argon2id                   fuzz_stretch
#include "../../main/vault.c"
#undef randombytes_buf
#undef crypto_aead_chacha20poly1305_ietf_keygen
#undef crypto_pwhash_argon2id

/* ---- The input ---------------------------------------------------------------- */
static const uint8_t *s_in, *s_end;
static uint8_t byte(void)
{
    return s_in < s_end ? *s_in++ : 0;
}
// Up to max bytes of text, cut at the first 0. Static: one at a time.
static const char *text(size_t max)
{
    static char t[1300];
    size_t n = byte() | (size_t)byte() << 8;
    n %= max + 1;
    if (n > (size_t)(s_end - s_in)) n = s_end - s_in;
    memcpy(t, s_in, n);
    t[n] = '\0';
    s_in += n;
    return t;
}

static const struct {
    const char *ns, *key;
} SETTINGS[] = {
    {"vault", "lock"}, {"vault", "ssh.key"}, {"vault", "vpn.priv"}, {"vault", "fails"},
    {"ssh", "key"},    {"vpn", "priv"},      {"vault", "off"},
};
#define N_SETTINGS (sizeof(SETTINGS) / sizeof(SETTINGS[0]))
static uint8_t s_true_key[KEY]; // the data key the vault was made with

// The rules that hold after every step.
static void check_state(void)
{
    const bool lock = value_of("vault", "lock") != NULL;
    if ((vault_state() == VAULT_OFF) != !lock)
        __builtin_trap(); // a lock, also a damaged one, means a passphrase
    if (vault_damaged() && (!lock || vault_state() == VAULT_OFF)) __builtin_trap();
    if (vault_looks_locked() != (vault_state() == VAULT_LOCKED)) __builtin_trap();
    if (vault_wait_seconds() > WAIT_MAX_S) __builtin_trap();
}

static void get_one(int which, size_t cap)
{
    const char *ns = SECRETS[which].ns, *key = SECRETS[which].key;
    char name[16], vname[40];
    name_of(ns, key, name);
    snprintf(vname, sizeof(vname), "vault/%s", name);
    char *out = malloc(cap); // exactly cap bytes: reading or writing past them is noticed
    const vault_state_t state = vault_state();
    const char *stored = state == VAULT_OFF ? value_of(ns, key) : value_of("vault", name);
    char was[1200] = "";
    if (stored) snprintf(was, sizeof(was), "%s", stored);
    const secret_t r = secret_get(ns, key, out, cap);
    if (r == SECRET_OK || r == SECRET_NONE) {
        if (!memchr(out, '\0', cap)) __builtin_trap();
    }
    if (r == SECRET_NONE && stored)
        __builtin_trap(); // one is there: never "none", or a new key replaces it
    if (r == SECRET_LOCKED && state != VAULT_LOCKED) __builtin_trap();
    if (r == SECRET_OK) {
        if (!stored) __builtin_trap();
        if (state == VAULT_OFF && strcmp(out, was)) __builtin_trap();
        // Under a passphrase: only what was sealed for this name, never another one's or a planted one.
        if (state != VAULT_OFF && !is_genuine(vname, was)) __builtin_trap();
    }
    free(out);
}

static void start(void)
{
    memset(s_set, 0, sizeof(s_set));
    s_full = false;
    s_ngenuine = 0;
    s_random = 1;
    s_now = 1000;
    s_open = false;
    memset(s_data_key, 0, sizeof(s_data_key));
    s_timed = false;
    s_settled = false;
    s_not_before = 0;
    put("ssh", "key", PEM);
    put("vpn", "priv", WG);
    s_pass_given = 0;
    if (!vault_protect(PASS[0])) __builtin_trap();
    s_pass_given = -1;
    memcpy(s_true_key, s_data_key, KEY);
    vault_lock();
}

int LLVMFuzzerInitialize(int *argc, char ***argv)
{
    return sodium_init() < 0 ? 2 : 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    s_in = data, s_end = data + size;
    start();
    for (int steps = 0; s_in < s_end && steps < 64; steps++) {
        const uint8_t op = byte();
        switch (op % 9) {
        case 0: {
            const uint8_t which = byte();
            const char *t = text(1250);
            put(SETTINGS[which % N_SETTINGS].ns, SETTINGS[which % N_SETTINGS].key,
                which & 0x80 ? NULL : t);
            break;
        }
        case 1: {
            uint8_t raw[sizeof(lock_t) + 8] = {0};
            const size_t n = byte() % (sizeof(raw) + 1);
            for (size_t i = 0; i < n; i++)
                raw[i] = byte();
            char b64[sodium_base64_ENCODED_LEN(sizeof(raw), sodium_base64_VARIANT_ORIGINAL)];
            sodium_bin2base64(b64, sizeof(b64), raw, n, sodium_base64_VARIANT_ORIGINAL);
            put("vault", "lock", b64);
            break;
        }
        case 2: {
            lock_t l;
            for (size_t i = 0; i < LOCK_HEADER; i++)
                ((uint8_t *)&l)[i] = byte();
            if (op & 0x10)
                l.version = 1, l.passes = 1 + l.passes % 10,
                l.mem_mb = 1 + l.mem_mb % 16; // mostly what read_lock() takes
            uint8_t key[KEY], data_key[KEY];
            const int p = op >> 6 & 1;
            if (op & 0x20)
                fuzz_random(
                    data_key,
                    KEY); // another data key: opens, but the keys sealed with the first don't
            else
                memcpy(data_key, s_true_key, KEY);
            fuzz_stretch(key, KEY, PASS[p], strlen(PASS[p]), l.salt, l.passes,
                         (size_t)l.mem_mb << 20, crypto_pwhash_argon2id_ALG_ARGON2ID13);
            seal(key, &l, LOCK_HEADER, data_key, KEY, l.sealed);
            char b64[sodium_base64_ENCODED_LEN(sizeof(lock_t), sodium_base64_VARIANT_ORIGINAL)];
            sodium_bin2base64(b64, sizeof(b64), (uint8_t *)&l, sizeof(l),
                              sodium_base64_VARIANT_ORIGINAL);
            put("vault", "lock", b64);
            genuine(p ? "vault/lock 1" : "vault/lock 0", b64);
            break;
        }
        case 3: {
            const int as = byte() & 1, made_for = op & 0x10 ? !as : as;
            char name[16], made[16], vname[40];
            name_of(SECRETS[as].ns, SECRETS[as].key, name);
            name_of(SECRETS[made_for].ns, SECRETS[made_for].key, made);
            const char *t = text(SECRET_MAX + 40);
            const size_t n = strlen(t);
            static uint8_t raw[NONCE + SECRET_MAX + 40 + TAG];
            static char b64[sodium_base64_ENCODED_LEN(sizeof(raw), sodium_base64_VARIANT_ORIGINAL)];
            seal(s_true_key, made, strlen(made), t, n, raw);
            sodium_bin2base64(b64, sizeof(b64), raw, NONCE + n + TAG,
                              sodium_base64_VARIANT_ORIGINAL);
            put("vault", name, b64);
            snprintf(vname, sizeof(vname), "vault/%s", name);
            if (as == made_for) genuine(vname, b64);
            break;
        }
        case 4: {
            const int p = op >> 4 & 1;
            char was[1200] = "";
            const char *lock = value_of("vault", "lock");
            if (lock) snprintf(was, sizeof(was), "%s", lock);
            s_pass_given = p;
            const bool open = vault_unlock(PASS[p]);
            s_pass_given = -1;
            // Only a lock sealed with this very passphrase opens
            if (open && (!lock || !is_genuine(p ? "vault/lock 1" : "vault/lock 0", was)))
                __builtin_trap();
            if (open && vault_state() != VAULT_OPEN) __builtin_trap();
            // Opened: no readable key left next to the passphrase (one too long to be a key can't be read anyway)
            for (size_t i = 0; open && !s_full && i < N_SECRETS; i++) {
                const char *v = value_of(SECRETS[i].ns, SECRETS[i].key);
                if (v && strlen(v) <= SECRET_MAX) __builtin_trap();
            }
            break;
        }
        case 5: get_one(byte() & 1, 1 + (byte() | (size_t)byte() << 8) % 800); break;
        case 6:
            s_now += byte();
            if (op & 0x20) {
                char b64[sodium_base64_ENCODED_LEN(KEY, sodium_base64_VARIANT_ORIGINAL)];
                sodium_bin2base64(b64, sizeof(b64), s_true_key, KEY,
                                  sodium_base64_VARIANT_ORIGINAL);
                put("vault", "off", b64);
            }
            if (op & 0x10) {
                s_open = s_timed = s_settled = false;
                memset(s_data_key, 0, sizeof(s_data_key));
                vault_state(); // the first look after a start settles that
                if (!s_full && value_of("vault", "off"))
                    __builtin_trap(); // finished, undone or deleted
            }
            break;
        case 7: {
            const uint8_t what = byte();
            switch (what % 6) {
            case 0: vault_lock(); break;
            case 1: {
                const bool was_open = vault_state() == VAULT_OPEN;
                if (vault_off() && (!was_open || value_of("vault", "lock"))) __builtin_trap();
                break;
            }
            case 2:
                if (vault_forget() && (value_of("vault", "lock") || value_of("vault", "ssh.key") ||
                                       value_of("vault", "vpn.priv") || value_of("ssh", "key") ||
                                       value_of("vpn", "priv")))
                    __builtin_trap();
                break;
            case 3: {
                const vault_state_t was = vault_state();
                s_pass_given = what >> 7;
                const bool done = vault_protect(PASS[s_pass_given]);
                s_pass_given = -1;
                if (done && was == VAULT_LOCKED)
                    __builtin_trap(); // changing it needs the old one first
                if (vault_state() == VAULT_OPEN)
                    memcpy(s_true_key, s_data_key, KEY); // a new one, if there was no passphrase
                break;
            }
            default: {
                const int i = what & 0x80 ? 1 : 0;
                const vault_state_t was = vault_state();
                const char *t = text(SECRET_MAX + 40);
                if (secret_set(SECRETS[i].ns, SECRETS[i].key, what & 0x40 ? NULL : t) &&
                    was == VAULT_LOCKED)
                    __builtin_trap();
                break;
            }
            }
            break;
        }
        case 8: s_full = op & 0x10; break;
        }
        check_state();
    }
    return 0;
}
