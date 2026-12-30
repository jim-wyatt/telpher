// PC test of main/vault.c; run by test/vault.sh.
//
// The vault keeps the SSH and WireGuard private keys, encrypted with
// ChaCha20-Poly1305 under a passphrase if there is one (docs/how-it-works.md,
// "Passphrase"). What must never happen: a key lost, a key left readable in
// flash, a wrong passphrase let in, or damaged data taken as genuine. On the
// Tab5 the settings live in NVS, the key-value store in flash (board.c); here
// a small array stands in for it, and it can "lose power" after any number of
// writes. Built with AddressSanitizer by test/vault.sh.
//
//   vault_test                run all the checks
//   vault_test PASSPHRASE     print the Argon2id key for it (test/vault.sh compares it)
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "vault.h"

static int s_failed;
static void check(const char *what, bool ok) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); s_failed += !ok; }

/* ---- Settings in memory, with a power cut after any number of writes ------------- */
static struct { char name[40], value[1200]; } s_flash[16], s_saved[16];
static int s_writes_left = -1; // -1: no power cut
// New values that still fit; then the flash is full, and only erasing works. -1: no limit
static int s_room = -1;
// The entry for ns/key: its index, or ~index of a free one (a negative number) if there is none.
static int slot(const char *ns, const char *key)
{
    char name[40];
    int empty = -1;
    snprintf(name, sizeof(name), "%s/%s", ns, key);
    for (int i = 0; i < 16; i++) {
        if (!strcmp(s_flash[i].name, name)) return i;
        if (!s_flash[i].name[0] && empty < 0) empty = i;
    }
    return ~empty;
}
bool setting_get(const char *ns, const char *key, char *out, size_t cap)
{
    const int i = slot(ns, key);
    out[0] = '\0';
    if (i < 0 || strlen(s_flash[i].value) >= cap) return false;
    strcpy(out, s_flash[i].value);
    return true;
}
bool setting_exists(const char *ns, const char *key) { return slot(ns, key) >= 0; } // also one that setting_get() can't read
bool setting_set(const char *ns, const char *key, const char *value)
{
    if (strlen(ns) > 15 || strlen(key) > 15) abort(); // NVS's limit
    if (s_writes_left == 0) return false;
    if (s_writes_left > 0) s_writes_left--;
    int i = slot(ns, key);
    if (!value) { if (i >= 0) memset(&s_flash[i], 0, sizeof(s_flash[i])); return true; }
    if (i >= 0 && !strcmp(s_flash[i].value, value)) return true; // NVS writes nothing then
    if (s_room == 0) return false;
    if (s_room > 0) s_room--;
    if (i < 0) i = ~i;
    snprintf(s_flash[i].name, sizeof(s_flash[i].name), "%s/%s", ns, key);
    if (strlen(value) >= sizeof(s_flash[i].value)) abort();
    strcpy(s_flash[i].value, value);
    return true;
}
void setting_purge(const char *ns) {}
static bool flash_has(const char *text)
{
    for (int i = 0; i < 16; i++) if (strstr(s_flash[i].value, text)) return true;
    return false;
}

/* ---- vault.c itself, so that a restart can be played ------------------------------- */
// vault.c is included as source, not linked, so the tests can reach its
// static variables (s_open, s_data_key) and play a restart by clearing them.
// VAULT_NOW() replaces the board's clock with one the test moves by hand.
static int64_t s_now; // seconds: the wait after a wrong guess runs on this clock
#define VAULT_NOW() s_now
#include "../main/vault.c"
// A restart wipes what is in RAM, and a day passes (the waiting time is meant to be tested separately)
static void restart(void)
{
    s_open = false;
    memset(s_data_key, 0, sizeof(s_data_key));
    s_writes_left = -1;
    s_room = -1;
    s_timed = false;
    s_settled = false;
    s_now += 86400;
}
// Most tests are not about the waiting time: each try comes long after the last
static bool raw_unlock(const char *p) { return vault_unlock(p); }
static bool patient_unlock(const char *p) { s_now += 100; return vault_unlock(p); }
#define vault_unlock patient_unlock

#define PEM  "-----BEGIN OPENSSH PRIVATE KEY-----\nc2VjcmV0LXNzaA==\n-----END OPENSSH PRIVATE KEY-----\n"
#define WG   "d2lyZWd1YXJkLXNlY3JldC0wMTIzNDU2Nzg5MDEyMzQ="
#define PSK  "cHJlc2hhcmVkLWtleS0wMTIzNDU2Nzg5MDEyMzQ1Njc="
#define PASS "five random words are good"
static char s_out[SECRET_MAX + 1];
static bool is(const char *ns, const char *key, const char *want) { return secret_get(ns, key, s_out, sizeof(s_out)) == SECRET_OK && !strcmp(s_out, want); }
// Both keys, and the WireGuard preshared key: every secret there is
static bool both(void)
{
    return is("ssh", "key", PEM) && is("vpn", "priv", WG) && is("vpn", "psk", PSK);
}
static void fresh(void)
{
    memset(s_flash, 0, sizeof(s_flash));
    restart();
    secret_set("ssh", "key", PEM);
    secret_set("vpn", "priv", WG);
    secret_set("vpn", "psk", PSK);
}
// A stored lock made of these bytes, in flash slot `i`
static void store_lock(int i, const uint8_t *bytes, size_t n)
{
    sodium_bin2base64(s_flash[i].value, sizeof(s_flash[i].value), bytes, n,
                      sodium_base64_VARIANT_ORIGINAL);
}
// A damaged lock: still locked, no key read, and none stored in plain text
static bool refused_as_damaged(void)
{
    return vault_state() == VAULT_LOCKED && vault_damaged() &&
           secret_get("ssh", "key", s_out, sizeof(s_out)) == SECRET_BAD &&
           !secret_set("ssh", "key", "plain-text");
}
#define VERSION offsetof(lock_t, version)
#define PASSES  offsetof(lock_t, passes)
#define MEM_MB  offsetof(lock_t, mem_mb)

// Whatever the moment of the power cut: after a restart both keys are there,
// and what the passphrase should have protected isn't readable.
static bool power_cuts(bool (*step)(void), bool starts_protected)
{
    fresh();
    if (starts_protected && !vault_protect(PASS)) return false;
    memcpy(s_saved, s_flash, sizeof(s_flash));
    for (int n = 0; n < 30; n++) {
        memcpy(s_flash, s_saved, sizeof(s_flash));
        restart();
        if (starts_protected && !vault_unlock(PASS)) return false;
        s_writes_left = n;
        const bool done = step();
        restart();
        // A passphrase that is asked for must protect, also before it is typed
        if (vault_state() == VAULT_LOCKED && (flash_has(PEM) || flash_has(WG) || flash_has(PSK))) {
            printf("     locked, but readable after %d writes\n", n);
            return false;
        }
        if (slot("vault", "on") >= 0 || slot("vault", "off") >= 0) {
            printf("     a note is left after %d writes\n", n);
            return false;
        }
        if (vault_state() == VAULT_LOCKED && !vault_unlock(PASS) && !vault_unlock("another passphrase")) return false;
        if (!both()) { printf("     lost after %d writes\n", n); return false; }
        if (vault_state() == VAULT_OPEN && (flash_has(PEM) || flash_has(WG) || flash_has(PSK))) {
            printf("     readable after %d writes\n", n);
            return false;
        }
        if (done) return n > 0;
    }
    return false;
}
static bool do_protect(void) { return vault_protect(PASS); }
static bool do_change(void) { return vault_protect("another passphrase"); }

// `passphrase forget`, with a readable key there from an older version of this
// app: whatever the moment of the power cut, no key can be read without the
// passphrase, and once that is gone no key is there.
static bool power_cuts_forget(void)
{
    for (int n = 0; n < 30; n++) {
        fresh();
        if (!vault_protect(PASS)) return false;
        restart();
        setting_set("ssh", "key", "older-version");
        s_writes_left = n;
        const bool done = vault_forget();
        const bool locked = slot("vault", "lock") >= 0;
        restart();
        if (vault_state() != (locked ? VAULT_LOCKED : VAULT_OFF)) return false;
        if (!locked && (flash_has("older-version") ||
                        secret_get("ssh", "key", s_out, sizeof(s_out)) != SECRET_NONE)) {
            printf("     no passphrase, but a key after %d writes\n", n);
            return false;
        }
        if (locked && (!vault_unlock(PASS) || !both())) return false;
        if (done) return n > 0 && !locked;
    }
    return false;
}

int main(int argc, char **argv)
{
    if (sodium_init() < 0) return 2;
    if (argc > 1) { // for test/vault.sh: the key that comes out of our Argon2
        uint8_t key[32], salt[16];
        memset(salt, 's', sizeof(salt));
        if (crypto_pwhash_argon2id(key, 32, argv[1], strlen(argv[1]), salt, 2, 16 << 20, crypto_pwhash_argon2id_ALG_ARGON2ID13)) return 1;
        for (int i = 0; i < 32; i++) printf("%02x", key[i]);
        puts("");
        return 0;
    }
    fresh();
    check("no passphrase: as before", vault_state() == VAULT_OFF && both() && flash_has(PEM));
    // One that can't be read is not "none": the caller would make a new key in its place.
    check("no passphrase: too long for the caller is damaged, not missing",
          secret_get("ssh", "key", s_out, 20) == SECRET_BAD && !s_out[0] && flash_has(PEM));
    check("no passphrase: a missing one is none",
          secret_get("ssh", "nothing", s_out, sizeof(s_out)) == SECRET_NONE);
    check("too short: refused, nothing changes", !vault_protect("1234567") && vault_state() == VAULT_OFF && both());
    check("set it", vault_protect(PASS) && vault_state() == VAULT_OPEN && both());
    check("no readable key is left",
          !flash_has(PEM) && !flash_has(WG) && !flash_has(PSK) && !flash_has("OPENSSH"));
    restart();
    check("after a restart: locked", vault_state() == VAULT_LOCKED && secret_get("ssh", "key", s_out, sizeof(s_out)) == SECRET_LOCKED && !s_out[0]);
    check("locked: no new key in its place", !secret_set("ssh", "key", "x") && !secret_set("vpn", "priv", "x") && !secret_set("ssh", "key", NULL));
    check("locked: can't be changed or removed", !vault_protect("another passphrase") && !vault_off());
    check("wrong passphrases", !vault_unlock("") && !vault_unlock("five random words are gooD") && !vault_unlock(PASS " ") && vault_state() == VAULT_LOCKED);
    check("the right one", vault_unlock(PASS) && both());
    check("a wrong one while open: refused, stays open", !vault_unlock("no") && both());
    check("a new secret is encrypted too", secret_set("vpn", "priv", "new-secret") && is("vpn", "priv", "new-secret") && !flash_has("new-secret"));
    check("too long for the caller: damaged, not cut off", secret_get("ssh", "key", s_out, 20) == SECRET_BAD && !s_out[0]);
    check("erase one", secret_set("vpn", "priv", NULL) && secret_get("vpn", "priv", s_out, sizeof(s_out)) == SECRET_NONE);
    {
        // The encrypted copy too large to read (flash trouble looks the same): damaged.
        const int i = slot("vault", "ssh.key");
        if (i >= 0) memset(s_flash[i].value, 'A', sizeof(s_flash[i].value) - 1);
        check("an encrypted one that can't be read is damaged, not missing",
              i >= 0 && secret_get("ssh", "key", s_out, sizeof(s_out)) == SECRET_BAD);
    }

    fresh();
    vault_protect(PASS);
    check("change it", vault_protect("another passphrase") && both());
    restart();
    check("only the new one opens", !vault_unlock(PASS) && vault_unlock("another passphrase") && both());
    check("off: readable again", vault_off() && vault_state() == VAULT_OFF && both() &&
                                     flash_has(WG) && flash_has(PSK) && slot("vault", "lock") < 0);

    fresh();
    vault_protect(PASS);
    restart();
    check("forget: the keys are gone", vault_forget() && vault_state() == VAULT_OFF && secret_get("ssh", "key", s_out, sizeof(s_out)) == SECRET_NONE);
    check("and new ones can be made", secret_set("ssh", "key", "new") && is("ssh", "key", "new"));

    memset(s_flash, 0, sizeof(s_flash));
    restart();
    check("before there are any keys", vault_protect(PASS) && secret_get("ssh", "key", s_out, sizeof(s_out)) == SECRET_NONE && secret_set("ssh", "key", PEM) && !flash_has(PEM));

    // An older version of the app has run: it can't see the encrypted keys and made its own.
    fresh();
    vault_protect(PASS);
    restart();
    setting_set("ssh", "key", "older-version");
    check("older version's key: ours stays, its goes", vault_unlock(PASS) && both() && !flash_has("older-version"));

    // Somebody changes what is stored
    fresh();
    vault_protect(PASS);
    const int a = slot("vault", "ssh.key"), b = slot("vault", "vpn.priv"), l = slot("vault", "lock");
    char keep[1200];
    strcpy(keep, s_flash[a].value);
    strcpy(s_flash[a].value, s_flash[b].value);
    check("one secret in the other's place: refused", secret_get("ssh", "key", s_out, sizeof(s_out)) == SECRET_BAD && !s_out[0]);
    strcpy(s_flash[a].value, keep);
    bool ok = true;
    for (size_t i = 0; i < strlen(keep) - 4; i += 7) {
        s_flash[a].value[i] = keep[i] == 'A' ? 'B' : 'A';
        ok = ok && secret_get("ssh", "key", s_out, sizeof(s_out)) == SECRET_BAD;
        s_flash[a].value[i] = keep[i];
    }
    check("changed bytes: refused", ok && both());
    restart();
    strcpy(keep, s_flash[l].value);
    const char *bad[] = {"", "A", "////////////", "AQAAAA==", "not base64!"};
    for (int i = 0; i < 5; i++) { strcpy(s_flash[l].value, bad[i]); ok = ok && !vault_unlock(PASS) && vault_state() == VAULT_LOCKED; }
    for (int i = 0; i < 6; i++) { strcpy(s_flash[l].value, keep); s_flash[l].value[i] = '/'; ok = ok && !vault_unlock(PASS); }
    strcpy(s_flash[l].value, keep);
    check("damaged lock: stays locked, no crash", ok && vault_unlock(PASS) && both());

    // Lock again
    fresh();
    check("no passphrase: nothing to lock", !vault_lock() && vault_state() == VAULT_OFF && both());
    vault_protect(PASS);
    uint8_t zero[KEY] = {0};
    check("lock: the keys can't be had without it", vault_lock() && vault_state() == VAULT_LOCKED && !memcmp(s_data_key, zero, KEY) &&
                                                       secret_get("ssh", "key", s_out, sizeof(s_out)) == SECRET_LOCKED && !s_out[0] &&
                                                       !secret_set("vpn", "priv", "x") && !flash_has(PEM));
    check("and it opens again with the passphrase", vault_unlock(PASS) && both());

    // A lock that can't be read is still a lock
    fresh();
    vault_protect(PASS);
    restart();
    const int lk = slot("vault", "lock");
    char good_lock[1200], odd[1200];
    strcpy(good_lock, s_flash[lk].value);
    memset(odd, 'A', 1000); // too long for what reads it
    odd[1000] = '\0';
    strcpy(s_flash[lk].value, odd);
    check("lock too long to read: damaged, not off", vault_state() == VAULT_LOCKED && vault_damaged() && !vault_unlock(PASS));
    check("damaged: no key is read or stored in plain text",
          secret_get("ssh", "key", s_out, sizeof(s_out)) == SECRET_BAD && !secret_set("ssh", "key", "plain-text") &&
              !secret_set("vpn", "priv", "plain-text") && !vault_protect("another passphrase") && !vault_off() && !flash_has("plain-text"));
    uint8_t raw[sizeof(lock_t)];
    size_t raw_n = 0;
    sodium_base642bin(raw, sizeof(raw), good_lock, strlen(good_lock), NULL, &raw_n, NULL, sodium_base64_VARIANT_ORIGINAL);
    ok = raw_n == sizeof(lock_t);
    // Version, passes and memory: each limit from both sides. Inside them the
    // lock is readable (and won't open, as these fields are sealed in too);
    // outside, from another version of the app or damaged, it is damaged.
    static const struct {
        size_t at;
        uint8_t value;
        bool damaged;
    } fields[] = {
        {VERSION, 0, true}, {VERSION, 2, true},  {VERSION, 9, true},  {PASSES, 0, true},
        {PASSES, 1, false}, {PASSES, 10, false}, {PASSES, 11, true},  {PASSES, 99, true},
        {MEM_MB, 0, true},  {MEM_MB, 1, false},  {MEM_MB, 16, false}, {MEM_MB, 17, true},
        {MEM_MB, 64, true},
    };
    bool limits = ok;
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        uint8_t cut[sizeof(lock_t)];
        memcpy(cut, raw, sizeof(cut));
        cut[fields[i].at] = fields[i].value;
        store_lock(lk, cut, sizeof(cut));
        if (fields[i].damaged)
            ok = ok && refused_as_damaged();
        else
            limits = limits && vault_state() == VAULT_LOCKED && !vault_damaged() &&
                     secret_get("ssh", "key", s_out, sizeof(s_out)) == SECRET_LOCKED;
    }
    check("a lock from another version: the same", ok && !flash_has("plain-text"));
    check("passes 1 to 10 and 1 to 16 MB are a lock that can be read", limits);
    // One byte short, one byte over, and text that is no base64 at all
    uint8_t longer[sizeof(lock_t) + 1] = {0};
    memcpy(longer, raw, sizeof(raw));
    store_lock(lk, raw, sizeof(raw) - 1);
    ok = refused_as_damaged();
    store_lock(lk, longer, sizeof(longer));
    ok = ok && refused_as_damaged();
    strcpy(s_flash[lk].value, "not base64!");
    ok = ok && refused_as_damaged();
    check("a lock of the wrong length, or no base64: damaged", ok && !flash_has("plain-text"));
    strcpy(s_flash[lk].value, good_lock);
    check("the intact lock is not damaged", !vault_damaged() && vault_unlock(PASS) && both());
    strcpy(s_flash[lk].value, odd);
    check("starting over is still possible", vault_forget() && vault_state() == VAULT_OFF && !vault_damaged() && secret_set("ssh", "key", "new") && is("ssh", "key", "new"));

    // The status bar's question never waits: while another task holds the
    // vault (setting a passphrase takes seconds), the last answer
    fresh();
    ok = !vault_looks_locked();
    vault_protect(PASS);
    ok = ok && !vault_looks_locked();
    vault_lock();
    ok = ok && vault_looks_locked();
    pthread_mutex_lock(&s_mutex); // as vault_protect() in another task
    s_open = true;
    ok = ok && vault_looks_locked(); // returned at once, with the last answer
    pthread_mutex_unlock(&s_mutex);
    check("the status bar never waits for the vault", ok && !vault_looks_locked());
    s_open = false;

    // Wrong guesses make the next one wait
    fresh();
    vault_protect(PASS);
    restart();
    check("a first wrong guess", !raw_unlock("wrong one") && vault_wait_seconds() == 2);
    check("the right one is refused while waiting", !raw_unlock(PASS) && vault_state() == VAULT_LOCKED && vault_wait_seconds() == 2);
    s_now += 1;
    check("the wait runs down", vault_wait_seconds() == 1);
    s_now += 1;
    ok = vault_wait_seconds() == 0;
    const unsigned want[] = {4, 8, 16, 32, 60, 60, 60};
    for (int i = 0; i < 7; i++) {
        ok = ok && !raw_unlock("wrong one") && vault_wait_seconds() == want[i];
        s_now += want[i];
    }
    check("2, 4, 8 ... up to a minute", ok);
    ok = !raw_unlock("wrong one");
    s_open = false;
    s_timed = false; // restarting (no time passes)
    check("a restart doesn't start over", ok && vault_wait_seconds() == 60 && !raw_unlock(PASS) && vault_state() == VAULT_LOCKED);
    s_now += 60;
    check("the right one, once the wait is over", raw_unlock(PASS) && both() && vault_wait_seconds() == 0 && slot("vault", "fails") < 0);
    restart();
    check("and the count starts again", !raw_unlock("wrong one") && vault_wait_seconds() == 2);
    // The plug pulled while it is being checked still counts as a guess
    s_now += 2;
    s_writes_left = 1; // the count is written, and then nothing more
    raw_unlock(PASS);
    restart();
    s_now -= 86400;
    check("counted before it is checked", vault_wait_seconds() > 0);
    s_now += 100;

    // A lock made by an earlier version (two passes) is made stronger once it is opened
    fresh();
    vault_protect(PASS);
    lock_t old = {.version = 1, .passes = 2, .mem_mb = 16};
    uint8_t old_key[KEY];
    char old_b64[sodium_base64_ENCODED_LEN(sizeof(lock_t), sodium_base64_VARIANT_ORIGINAL)];
    randombytes_buf(old.salt, sizeof(old.salt));
    stretch(PASS, &old, old_key);
    seal(old_key, &old, LOCK_HEADER, s_data_key, KEY, old.sealed);
    sodium_bin2base64(old_b64, sizeof(old_b64), (uint8_t *)&old, sizeof(old), sodium_base64_VARIANT_ORIGINAL);
    setting_set("vault", "lock", old_b64);
    restart();
    lock_t now_l;
    check("an old lock opens", read_lock(&now_l) && now_l.passes == 2 && vault_unlock(PASS) && both());
    restart();
    check("and is stronger afterwards", read_lock(&now_l) && now_l.passes == LOCK_PASSES && vault_unlock(PASS) && both());

    // The limits on what is stored and typed
    fresh();
    vault_protect(PASS);
    char big[SECRET_MAX + 2];
    memset(big, 'k', SECRET_MAX + 1);
    big[SECRET_MAX + 1] = '\0';
    check("a secret over 700 bytes: refused, the old one stays",
          !secret_set("ssh", "key", big) && both() && !flash_has("kkkk"));
    big[SECRET_MAX] = '\0';
    check("700 bytes: stored, encrypted, and read back whole",
          secret_set("ssh", "key", big) && is("ssh", "key", big) && !flash_has("kkkk"));
    {
        const int i = slot("vault", "ssh.key");
        strcpy(s_flash[i].value, "AQAAAA=="); // base64, but shorter than a nonce and a tag
        ok = secret_get("ssh", "key", s_out, sizeof(s_out)) == SECRET_BAD && !s_out[0];
        strcpy(s_flash[i].value, "not base64!");
        check("an encrypted one too short, or no base64: damaged",
              ok && secret_get("ssh", "key", s_out, sizeof(s_out)) == SECRET_BAD && !s_out[0]);
    }
    fresh();
    char longest[PASSPHRASE_MAX + 2];
    memset(longest, 'p', PASSPHRASE_MAX + 1);
    longest[PASSPHRASE_MAX + 1] = '\0';
    check("a passphrase over 128 characters: refused, nothing changes",
          !vault_protect(longest) && vault_state() == VAULT_OFF && both() && flash_has(PEM));
    longest[PASSPHRASE_MAX] = '\0';
    ok = vault_protect(longest);
    restart();
    check("128 characters: set, and it opens",
          ok && !vault_unlock(PASS) && vault_unlock(longest) && both());

    // The count of wrong guesses stops at 100, and an unreadable count is no count
    fresh();
    vault_protect(PASS);
    setting_set("vault", "fails", "100");
    restart();
    ok = vault_wait_seconds() == WAIT_MAX_S;
    s_now += WAIT_MAX_S;
    ok = ok && !raw_unlock("wrong one") && vault_wait_seconds() == WAIT_MAX_S &&
         !strcmp(s_flash[slot("vault", "fails")].value, "100");
    s_now += WAIT_MAX_S;
    check("100 wrong guesses: the count stays at 100, the wait at a minute",
          ok && raw_unlock(PASS) && slot("vault", "fails") < 0);

    // Flash that fails to write: what was there stays usable, and no key is left behind in RAM
    fresh();
    s_writes_left = 0;
    ok = !vault_protect(PASS) && vault_state() == VAULT_OFF && both() && flash_has(PEM) &&
         !memcmp(s_data_key, zero, KEY);
    s_writes_left = 2; // both secrets are sealed, the lock is not written
    check("setting it fails: no passphrase, the keys as they were, no key in RAM",
          ok && !vault_protect(PASS) && vault_state() == VAULT_OFF && both() && flash_has(PEM) &&
              flash_has(WG) && !memcmp(s_data_key, zero, KEY));
    s_writes_left = -1;
    check("and it can be set afterwards", vault_protect(PASS) && both() && !flash_has(PEM));
    s_writes_left = 0;
    check("changing it fails: the old passphrase stays",
          !vault_protect("another passphrase") && vault_state() == VAULT_OPEN && both());
    restart();
    check("  and still opens", !vault_unlock("another passphrase") && vault_unlock(PASS) && both());
    s_writes_left = 0;
    check("off fails: still on, the keys still there",
          !vault_off() && vault_state() == VAULT_OPEN && slot("vault", "lock") >= 0 && both());
    s_writes_left = 0;
    check("forget fails: still on, the keys still there",
          !vault_forget() && vault_state() == VAULT_OPEN && both());
    s_writes_left = -1;
    {
        // The SSH key is written back readable, then the WireGuard key can't be read
        const int v = slot("vault", "vpn.priv");
        strcpy(keep, s_flash[v].value);
        s_flash[v].value[0] = s_flash[v].value[0] == 'A' ? 'B' : 'A';
        check("off fails half way: still on, and no key left readable",
              !vault_off() && vault_state() == VAULT_OPEN && is("ssh", "key", PEM) &&
                  vault_lock() && !flash_has(PEM));
        strcpy(s_flash[v].value, keep);
        check("  and it opens as before", vault_unlock(PASS) && both());
    }

    {
        // The flash is full after 0, 1, 2 ... new values: `off` goes through or is undone
        ok = true;
        int undone = 0;
        for (int n = 0; ok && n < 10; n++) {
            fresh();
            vault_protect(PASS);
            s_room = n;
            const bool off = vault_off();
            undone += !off;
            ok = off ? vault_state() == VAULT_OFF
                     : vault_state() == VAULT_OPEN && !flash_has(PEM) && !flash_has(WG) &&
                           !flash_has(PSK);
            ok = ok && both() && slot("vault", "off") < 0;
            restart();
            ok = ok && vault_state() == (off ? VAULT_OFF : VAULT_LOCKED) &&
                 (off || vault_unlock(PASS)) && both();
        }
        check("off with the flash nearly full: done, or undone with no key readable",
              ok && undone == 4);

        // Power cut right after the write that decides
        fresh();
        vault_protect(PASS);
        s_writes_left = 1;
        ok = !vault_off() && slot("vault", "off") >= 0 && slot("vault", "lock") >= 0 &&
             !flash_has(PEM);
        memcpy(s_saved, s_flash, sizeof(s_flash));
        restart();
        check("power cut in off: the next start finishes it",
              ok && vault_state() == VAULT_OFF && both() && flash_has(PEM) &&
                  slot("vault", "lock") < 0 && slot("vault", "off") < 0);
        memcpy(s_flash, s_saved, sizeof(s_flash));
        restart();
        s_room = 1; // that start has no room for all of them
        ok = vault_state() == VAULT_LOCKED && !flash_has(PEM) && slot("vault", "off") < 0;
        s_room = -1;
        check("  or undoes it, if it can't", ok && vault_unlock(PASS) && both());

        // A data key that isn't the right one must not cost the keys, or the passphrase
        const char *wrong[] = {"", "not base64!",
                               "AQAAAA==", "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA="};
        ok = true;
        for (int i = 0; i < 4; i++) {
            restart();
            setting_set("vault", "off", wrong[i]);
            ok = ok && vault_state() == VAULT_LOCKED && slot("vault", "off") < 0 &&
                 vault_unlock(PASS) && both();
        }
        check("a wrong data key left there: deleted, nothing else changes", ok);
        fresh();
        setting_set("vault", "off", wrong[3]);
        ok = vault_protect(PASS) && slot("vault", "off") < 0;
        restart();
        check("one left there before a passphrase is set: gone",
              ok && vault_state() == VAULT_LOCKED && vault_unlock(PASS) && both());
    }

    {
        // Power cut right after the lock is written: the next start deletes the
        // readable keys, before anybody has typed the passphrase
        fresh();
        ok = false;
        for (int n = 1; !ok && n < 10; n++) {
            fresh();
            s_writes_left = n;
            vault_protect(PASS);
            ok = slot("vault", "lock") >= 0;
        }
        ok = ok && flash_has(PEM) && flash_has(WG) && flash_has(PSK) && slot("vault", "on") >= 0;
        memcpy(s_saved, s_flash, sizeof(s_flash));
        restart();
        check("power cut in set: the next start deletes the readable keys, without the passphrase",
              ok && vault_state() == VAULT_LOCKED && !flash_has(PEM) && !flash_has(WG) &&
                  !flash_has(PSK) && slot("vault", "on") < 0);
        check("  and it opens", vault_unlock(PASS) && both());
        // That start can't write either: the one after it does
        memcpy(s_flash, s_saved, sizeof(s_flash));
        restart();
        s_writes_left = 1;
        ok = vault_state() == VAULT_LOCKED && slot("vault", "on") >= 0;
        restart();
        check("  a second power cut: the start after that one does it",
              ok && vault_state() == VAULT_LOCKED && !flash_has(PEM) && !flash_has(WG) &&
                  !flash_has(PSK) && slot("vault", "on") < 0 && vault_unlock(PASS) && both());
        // A readable key with no encrypted one is the only copy
        memcpy(s_flash, s_saved, sizeof(s_flash));
        restart();
        setting_set("vault", "vpn.psk", NULL);
        check("  a readable key that isn't encrypted stays, and is at the unlock",
              vault_state() == VAULT_LOCKED && flash_has(PSK) && !flash_has(PEM) &&
                  vault_unlock(PASS) && both() && !flash_has(PSK));
        // The note alone, without a lock, deletes no key
        fresh();
        setting_set("vault", "on", "1");
        restart();
        check("the note without a passphrase: deleted, the keys stay",
              vault_state() == VAULT_OFF && slot("vault", "on") < 0 && both() && flash_has(PEM));
    }

    // Guesses that can't be counted, because the flash is full: the longest
    // wait, also after each start, but the owner still gets in
    fresh();
    vault_protect(PASS);
    restart();
    s_room = 0;
    ok = vault_wait_seconds() == WAIT_MAX_S && !raw_unlock(PASS) && vault_state() == VAULT_LOCKED;
    s_now += WAIT_MAX_S;
    ok = ok && !raw_unlock("wrong one") && vault_wait_seconds() == WAIT_MAX_S;
    s_timed = false; // restarting (no time passes)
    ok = ok && vault_wait_seconds() == WAIT_MAX_S && !raw_unlock(PASS);
    s_now += WAIT_MAX_S;
    check("flash full: each guess waits a minute, also after a restart", ok);
    check("  and the right one still opens",
          raw_unlock(PASS) && both() && vault_wait_seconds() == 0);
    restart();
    ok = !raw_unlock("wrong one") && vault_wait_seconds() == 2; // counted: 1
    s_room = 0;
    s_timed = false;
    check("  the same with a count already there", ok && vault_wait_seconds() == WAIT_MAX_S);
    restart();
    check("with room, a start leaves the count as it was",
          vault_wait_seconds() == 2 && !strcmp(s_flash[slot("vault", "fails")].value, "1"));

    // An older version made its own key while there was none in the vault. If
    // sealing it fails, the readable one must stay: it is the only copy.
    memset(s_flash, 0, sizeof(s_flash));
    restart();
    vault_protect(PASS);
    restart();
    setting_set("ssh", "key", "older-version");
    s_writes_left = 2; // the count of guesses, written and cleared; then nothing
    ok = vault_unlock(PASS) && flash_has("older-version") &&
         secret_get("ssh", "key", s_out, sizeof(s_out)) == SECRET_NONE;
    restart();
    check("sealing an older version's key fails: it stays, and is sealed at the next unlock",
          ok && vault_unlock(PASS) && is("ssh", "key", "older-version") &&
              !flash_has("older-version"));

    check("power cut while setting it", power_cuts(do_protect, false));
    check("power cut while changing it", power_cuts(do_change, true));
    check("power cut while removing it", power_cuts(vault_off, true));
    check("power cut while forgetting it", power_cuts_forget());
    puts(s_failed ? "FAILED" : "all passed");
    return s_failed != 0;
}
