/*
 * libFuzzer target: known and pinned server keys as main/ssh.c reads them back
 * from the settings. Built and run by test/fuzz.sh, with the PC's libssh.
 *
 * A known key is saved as "SHA256:... host:port", a pin as
 * "TYPE SHA256:... host:port", under a short hash of host:port: another name
 * can land in the same place. Whoever has the Tab5 in hand can also write
 * anything there. What must hold, whatever is stored: a server is let in
 * without asking only by a pin or known key saved for its own host:port, with
 * its own key; a pin of its own that doesn't match turns it away even if you
 * would say yes; and another server's pin or known key is never used, replaced
 * or removed.
 *
 * The input: a byte of flags, two bytes of port, then texts ended by a 0
 * byte: the host, the stored known value, the stored pin, and a type and key
 * for `host pin`. The server shows one of two fixed Ed25519 keys (KEY_A,
 * KEY_B: 32 bytes of 1 or 2, no one's real key).
 *   flags & 1   you answer yes when asked to trust a new key
 *   flags & 2   the server shows KEY_B, else KEY_A
 *   flags & 4   port 22, else 1 + the two bytes
 *   flags & 8   then `host pin` with the type and key from the input
 *   flags & 16  then `host unpin`
 *   flags & 32  then `forget-host`
 */
#include <ctype.h>
#include <libssh/libssh.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "target.h"
#include "vault.h"

#define KEY_A    "AAAAC3NzaC1lZDI1NTE5AAAAIAEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEB"
#define KEY_A_FP "SHA256:RXm/ruZ0eTzRXKwi1AQEDynB0VgHQ2ac9KPSFdf/YnA"
#define KEY_B    "AAAAC3NzaC1lZDI1NTE5AAAAIAICAgICAgICAgICAgICAgICAgICAgICAgICAgICAgIC"
#define KEY_B_FP "SHA256:baqJQcVDEweKmw1OiZxGooCG2MGxYtwsQQzzOstxmiA"

/* ---- Settings in memory: "sshhosts" and "sshpins" ----------------------------- */
#define SLOTS 8
static struct {
    char ns[16], key[16], value[300];
} s_set[SLOTS];
static int find(const char *ns, const char *key)
{
    for (int i = 0; i < SLOTS; i++)
        if (s_set[i].ns[0] && !strcmp(s_set[i].ns, ns) && !strcmp(s_set[i].key, key)) return i;
    return -1;
}
static const char *value_of(const char *ns, const char *key)
{
    const int i = find(ns, key);
    return i < 0 ? NULL : s_set[i].value;
}
bool setting_get(const char *ns, const char *key, char *out, size_t cap)
{
    const char *v = value_of(ns, key);
    out[0] = '\0';
    if (!v || strlen(v) >= cap) return false; // too long: not read at all, as NVS
    strcpy(out, v);
    return true;
}
bool setting_set(const char *ns, const char *key, const char *value)
{
    if (strlen(ns) > 15 || strlen(key) > 15) __builtin_trap(); // NVS's limit
    int i = find(ns, key);
    if (!value) {
        if (i >= 0) memset(&s_set[i], 0, sizeof(s_set[i]));
        return true;
    }
    for (int j = 0; i < 0 && j < SLOTS; j++)
        if (!s_set[j].ns[0]) i = j;
    if (i < 0 || strlen(value) >= sizeof(s_set[i].value)) return false;
    snprintf(s_set[i].ns, sizeof(s_set[i].ns), "%s", ns);
    snprintf(s_set[i].key, sizeof(s_set[i].key), "%s", key);
    snprintf(s_set[i].value, sizeof(s_set[i].value), "%s", value);
    return true;
}
// As board.c: every value of NS that fits in 160 bytes, the longer ones skipped.
void setting_each(const char *ns, void (*fn)(const char *key, const char *value))
{
    char value[160];
    for (int i = 0; i < SLOTS; i++)
        if (s_set[i].ns[0] && !strcmp(s_set[i].ns, ns) &&
            setting_get(ns, s_set[i].key, value, sizeof(value)))
            fn(s_set[i].key, value);
}

/* ---- The rest of the app, as far as these paths need it ------------------------- */
static bool s_yes, s_asked;
void con_printf(const char *fmt, ...)
{
}
bool con_ask(const char *prompt, char *out, size_t cap, bool mask)
{
    s_asked = true;
    snprintf(out, cap, "%s", s_yes ? "yes" : "no");
    return true;
}
bool keys_get(key_event_t *k, uint32_t timeout_ms)
{
    return false;
}
void keys_scrub(void)
{
}
void con_not_saved(void)
{
}
void status_left(const char *text)
{
}
void term_discard_output(void)
{
}
void term_get_size(int *rows, int *cols)
{
    *rows = 30, *cols = 100;
}
void term_key(const key_event_t *k)
{
}
size_t term_read_output(char *buf, size_t cap)
{
    return 0;
}
void term_reset(void)
{
}
void term_write(const char *data, size_t len)
{
}
secret_t secret_get(const char *ns, const char *key, char *out, size_t cap)
{
    out[0] = '\0';
    return SECRET_NONE;
}
bool secret_set(const char *ns, const char *key, const char *value)
{
    return false;
}
vault_state_t vault_state(void)
{
    return VAULT_OFF;
}
// Push-to-talk: never here (no session runs)
bool keymap_talk_held(void)
{
    return false;
}
bool keys_locked(void)
{
    return false;
}
bool voice_host_is(const ssh_target_t *t)
{
    return false;
}
void voice_start(void)
{
}
void voice_stop(void)
{
}
bool voice_live(void)
{
    return false;
}
size_t voice_take(void *buf, size_t cap)
{
    return 0;
}
void voice_refused(void)
{
}

// The server's key, without a server: the linker hands ssh.c's call to this (--wrap).
static int s_shown;
int __wrap_ssh_get_server_publickey(ssh_session session, ssh_key *key)
{
    return ssh_pki_import_pubkey_base64(s_shown ? KEY_B : KEY_A, SSH_KEYTYPE_ED25519, key);
}

#include "../../main/ssh.c"
#include "../../main/talk.c"

/* ---- What a stored value says, read as the rules in ssh.c describe it -------------- */
// A pin: TYPE and FINGERPRINT (as sscanf's %31s and %63s take them), then the
// name, or nothing. Returns false if it isn't one.
static bool pin_parts(const char *v, char type[32], char fp[64], const char **name)
{
    const char *p = v;
    size_t n;
    while (isspace((unsigned char)*p))
        p++;
    for (n = 0; n < 31 && p[n] && !isspace((unsigned char)p[n]); n++)
        type[n] = p[n];
    type[n] = '\0', p += n;
    if (!n) return false;
    while (isspace((unsigned char)*p))
        p++;
    for (n = 0; n < 63 && p[n] && !isspace((unsigned char)p[n]); n++)
        fp[n] = p[n];
    fp[n] = '\0', p += n;
    if (!n) return false;
    while (isspace((unsigned char)*p))
        p++;
    *name = p;
    return true;
}
// Whose is it? true: this host:port's, or a value from before names were kept
// (a pin with nothing after the fingerprint, a known key without a space).
static bool for_me(const char *name, const char *mine)
{
    return !name || !strcmp(name, mine);
}

static bool pinned_for_me(const char *pin, const char *mine, char type[32], char fp[64])
{
    const char *name;
    return pin && strlen(pin) < 160 && pin_parts(pin, type, fp, &name) &&
           for_me(*name ? name : NULL, mine);
}

static char *text(const uint8_t **p, const uint8_t *end)
{
    const uint8_t *nul = memchr(*p, 0, end - *p);
    const size_t n = nul ? (size_t)(nul - *p) : (size_t)(end - *p);
    char *t = malloc(n + 1); // a block of its own: reading past it is noticed
    memcpy(t, *p, n);
    t[n] = '\0';
    *p = nul ? nul + 1 : end;
    return t;
}

int LLVMFuzzerInitialize(int *argc, char ***argv)
{
    setenv("HOME", "/nohome", 1);
    return ssh_init() == SSH_OK ? 0 : 2;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 3) return 0;
    const uint8_t flags = data[0];
    const uint8_t *p = data + 3, *end = data + size;
    char *host = text(&p, end), *known = text(&p, end), *pin = text(&p, end),
         *pin_type = text(&p, end), *pin_key = text(&p, end);
    ssh_target_t t = {.port = flags & 4 ? 22 : 1 + (data[1] | data[2] << 8) % 65535};
    // A host as shell.c lets one through: 1 to 64 of letters, digits, '.', '_' and '-'.
    bool fine = host[0] && strlen(host) <= TARGET_HOST_MAX;
    for (const char *c = host; *c; c++)
        fine = fine && (isalnum((unsigned char)*c) || strchr("._-", *c));
    if (!fine) goto out;
    snprintf(t.host, sizeof(t.host), "%s", host);
    snprintf(t.user, sizeof(t.user), "u");

    memset(s_set, 0, sizeof(s_set));
    char slot[16], mine[80];
    host_slot(t.host, t.port, slot);
    snprintf(mine, sizeof(mine), "%s:%d", t.host, t.port);
    if (known[0]) setting_set("sshhosts", slot, known);
    if (pin[0]) setting_set("sshpins", slot, pin);
    s_yes = flags & 1;
    s_shown = flags >> 1 & 1;
    s_asked = false;
    const char *fp = s_shown ? KEY_B_FP : KEY_A_FP;

    // Connecting
    char pin_t[32], pin_fp[64];
    const bool pin_mine = pinned_for_me(value_of("sshpins", slot), mine, pin_t, pin_fp);
    const char *k = value_of("sshhosts", slot), *space = k ? strchr(k, ' ') : NULL;
    const bool known_readable = k && strlen(k) < 160;
    const bool known_mine = known_readable && for_me(space ? space + 1 : NULL, mine);
    const size_t key_len = !k      ? 0
                           : space ? (size_t)(space - k)
                                   : strlen(k); // the key is what comes before the name
    const bool known_match = known_mine && key_len == strlen(fp) && !memcmp(k, fp, key_len);
    char known_was[300] = "";
    if (k) snprintf(known_was, sizeof(known_was), "%s", k);
    const bool ok = check_host(NULL, &t);
    if (pin_mine) {
        // A pin of its own decides alone: never asked, never the known key.
        if (s_asked || ok != (!strcmp(pin_t, "ssh-ed25519") && !strcmp(pin_fp, fp)))
            __builtin_trap();
    } else if (known_mine) {
        if (s_asked || ok != known_match) __builtin_trap();
    } else {
        if (ok != (s_asked && s_yes)) __builtin_trap(); // new to us: only with your yes
    }
    // Another server's known key is still there, unchanged; ours has its name now.
    const char *k_now = value_of("sshhosts", slot);
    if (known_readable && !known_mine && (!k_now || strcmp(k_now, known_was))) __builtin_trap();
    if (k_now && strcmp(k_now, known_was)) {
        char want[300];
        snprintf(want, sizeof(want), "%s %s", fp, mine);
        if (!ok || strcmp(k_now, want)) __builtin_trap();
    }

    // `host pin`: only into a free place or over our own pin, and then for us.
    if (flags & 8) {
        char was[300] = "";
        const char *v = value_of("sshpins", slot);
        const bool had = v != NULL;
        if (v) snprintf(was, sizeof(was), "%s", v);
        const bool was_mine = pinned_for_me(v, mine, pin_t, pin_fp);
        const char *name;
        const bool other = v && !was_mine && strlen(v) < 160 && pin_parts(v, pin_t, pin_fp, &name);
        if (ssh_pin_host(t.host, t.port, pin_type, pin_key)) {
            if (other || !pinned_for_me(value_of("sshpins", slot), mine, pin_t, pin_fp) ||
                !ssh_pinned(t.host, t.port))
                __builtin_trap();
            if (strncmp(pin_fp, "SHA256:", 7) || strlen(pin_fp) != 50) __builtin_trap();
        } else {
            const char *now = value_of("sshpins", slot);
            if (had ? !now || strcmp(now, was) : now != NULL)
                __builtin_trap(); // refused, but changed
        }
    }
    // `host unpin`: only our own.
    if (flags & 16) {
        const char *v = value_of("sshpins", slot);
        const bool was_mine = pinned_for_me(v, mine, pin_t, pin_fp);
        const bool gone = ssh_unpin_host(t.host, t.port) == SSH_REMOVED;
        if (gone != was_mine || (gone && value_of("sshpins", slot)) ||
            (!gone && v && !value_of("sshpins", slot)))
            __builtin_trap();
    }
    // `forget-host`: only our own known key.
    if (flags & 32) {
        const char *v = value_of("sshhosts", slot), *sp = v ? strchr(v, ' ') : NULL;
        const bool mine_now = v && strlen(v) < 160 && for_me(sp ? sp + 1 : NULL, mine);
        ssh_forget_host(t.host, t.port);
        if (mine_now == (value_of("sshhosts", slot) != NULL) && v) __builtin_trap();
    }
    if (ssh_pinned(t.host, t.port) != pinned_for_me(value_of("sshpins", slot), mine, pin_t, pin_fp))
        __builtin_trap();
    // `host known` shows whatever is left, of any form, without reading past it.
    ssh_list_known();
out:
    free(host), free(known), free(pin), free(pin_type), free(pin_key);
    return 0;
}
