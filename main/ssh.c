/*
 * The SSH client, on top of libssh.
 *
 *   connect -> check the server's identity -> log in -> open a terminal on
 *   the other side -> pass keys out and text in until it closes
 *
 * Every SSH server has a host key, a key pair that identifies it. During the
 * key exchange it proves that it holds the private half, so whoever shows the
 * same public key again is the same server. A fingerprint is a short hash of
 * that public key, for people to compare ("SHA256:..."). The trap is the first
 * connection: nothing is known yet, so you have to decide whether to trust it.
 *
 * Identity: the first time you connect to a host, you are shown its key
 * fingerprint and asked; the answer is saved in NVS. If the key is ever
 * different, the connection is refused (someone may be in the middle), until
 * `forget-host` removes the saved one. A pinned server (`host pin`) is never
 * asked about: only the pinned key of the pinned type is accepted, and only
 * that type is offered, so the server can't fall back to another of its keys.
 * Pinning is for when you know the server's key beforehand (from its admin, or
 * `ssh-keygen -l` on it): then even the first connection is checked.
 *
 * Login: first this board's own key (Ed25519, made on first use and kept in
 * NVS, see vault.c; `key` prints the public half for ~/.ssh/authorized_keys), then a
 * password, which is never stored and never logged.
 * Ed25519 is a signature scheme: we sign data that belongs to this one session
 * with the private key, and the server checks the signature with the public
 * key it was given. The private key never leaves the Tab5.
 *
 * Only libssh, app.h and vault.h are used, so test/ can also run this file on the PC.
 *
 * Works with: shell.c (`ssh`, `key`, `host`, `forget-host`, and asking
 * questions on the console), term.c (the terminal the session draws in),
 * keyboard.c (keys_get()), vault.c (our private key), board.c (settings: known
 * hosts in "sshhosts", pins in "sshpins"), update.c (ssh_fetch() brings
 * updates). test/ssh.sh runs it against a real server on the PC.
 * docs/how-it-works.md: "SSH".
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <libssh/libssh.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "keymap.h"
#include "talk.h"
#include "vault.h"

// Declared in libssh/server.h, and work for clients too
int ssh_send_keepalive(ssh_session session);
void ssh_set_message_callback(ssh_session session, int (*callback)(ssh_session session, ssh_message msg, void *data), void *data);

#ifndef QUIET_S
#define QUIET_S 30  // nothing from the server for so long: ask if it is still there
#endif
#define ANSWER_S 10 // and give it this long to answer

// Counts each step of a connection that got somewhere: the name was found, the
// server answered, a login step or a read was done. Every wait in between has a
// limit, 30 s at most (LOGIN_S), so the trial of a new version
// (update.c) knows the check hangs only when this stops moving for longer.
// Counting the whole check instead would let a slow network or someone on it,
// delaying each answer just under its limit, end the trial. Only the shell task
// writes it; volatile and one word, so the trial's task reads it whole.
static volatile uint32_t s_progress;
uint32_t ssh_progress(void)
{
    return s_progress;
}
static void moved(void)
{
    s_progress = s_progress + 1;
}

// Milliseconds from a clock that never jumps, also when the time of day is set.
static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static void wipe(void *p, size_t n) // a plain memset() at the end of a function is optimised away
{
    for (volatile unsigned char *c = p; n; n--) *c++ = 0;
}

// Text from the other side, or from anyone in between until we know who it is:
// without the control characters that would change our own screen.
static const char *harmless(const char *text)
{
    static char out[200];
    snprintf(out, sizeof(out), "%s", text ? text : "");
    for (char *c = out; *c; c++) if ((unsigned char)*c < 0x20 || *c == 0x7f) *c = '?';
    return out;
}

// As a static library libssh has to be started by hand, once.
static bool library_ready(void)
{
    static bool ready;
    // It looks for ~/.ssh/id_* and known_hosts. There are no users or home
    // folders here (ours are in NVS), so point it at one that doesn't exist.
    setenv("HOME", "/nohome", 0);
    if (!ready) ready = ssh_init() == SSH_OK;
    if (!ready) con_printf(C_ERR "libssh did not start" C_0 "\n");
    return ready;
}

/* ---- This board's key --------------------------------------------------- */
// Our private key from the vault, as a libssh key. create: make and save a new
// one if there is none yet. NULL: none, locked, damaged, or it can't be saved.
static ssh_key load_key(bool create)
{
    static char pem[600];
    ssh_key key = NULL;
    const secret_t have = secret_get("ssh", "key", pem, sizeof(pem));
    const bool imported = have == SECRET_OK && ssh_pki_import_privkey_base64(pem, NULL, NULL, NULL, &key) == SSH_OK;
    // Whatever came of it: also a key libssh could not read, or part of one,
    // must not stay in memory until the next login.
    wipe(pem, sizeof(pem));
    if (imported) return key;
    if (have == SECRET_LOCKED || have == SECRET_BAD) return NULL; // there is one: don't make another
    if (!create) return NULL;
    char *out = NULL;
    // libssh 0.12 replaced ssh_pki_generate() (still there, but deprecated); the
    // PC tests link the system's libssh, which may be older.
    // 0x000c00 is 0.12.0, as SSH_VERSION_INT() makes it; NULL means the defaults.
#if defined(LIBSSH_VERSION_INT) && LIBSSH_VERSION_INT >= 0x000c00
    if (ssh_pki_generate_key(SSH_KEYTYPE_ED25519, NULL, &key) != SSH_OK) return NULL;
#else
    if (ssh_pki_generate(SSH_KEYTYPE_ED25519, 0, &key) != SSH_OK) return NULL;
#endif
    if (ssh_pki_export_privkey_base64(key, NULL, NULL, NULL, &out) == SSH_OK) {
        const bool saved = secret_set("ssh", "key", out);
        wipe(out, strlen(out));
        ssh_string_free_char(out);
        if (saved) return key;
    }
    ssh_key_free(key); // a key we can't keep is of no use
    return NULL;
}

// Prints the public half as one authorized_keys line. Makes the key the first
// time, so `key` is all a new user has to type.
void ssh_show_key(void)
{
    if (!library_ready()) return;
    ssh_key key = load_key(true);
    char *b64 = NULL;
    if (!key || ssh_pki_export_pubkey_base64(key, &b64) != SSH_OK) {
        con_printf(C_ERR "could not make a key" C_0 "\n");
    } else {
        con_printf("This Tab5's public key. Add it as one line to ~/.ssh/authorized_keys on the\n"
                   "server, and it will let you in without a password:\n\n" C_HI "ssh-ed25519 %s tab5" C_0 "\n\n", b64);
    }
    ssh_string_free_char(b64);
    ssh_key_free(key);
}

// Deletes our key and makes a new one. Servers that knew the old one must be
// given the new one before they let us in again.
void ssh_new_key(void)
{
    if (secret_set("ssh", "key", NULL)) ssh_show_key();
    else con_printf(C_ERR "Could not replace it." C_0 "\n");
}

/* ---- Is this really the right server? ------------------------------------ */
// NVS keys are limited to 15 characters: use a hash of "host:port" (FNV-1a).
static void host_slot(const char *host, int port, char out[16])
{
    char name[80];
    snprintf(name, sizeof(name), "%s:%d", host, port);
    uint64_t h = 14695981039346656037ull;
    for (const char *p = name; *p; p++) h = (h ^ (unsigned char)*p) * 1099511628211ull;
    snprintf(out, 16, "%014llx", (unsigned long long)(h & 0xffffffffffffffull));
}

// The slot is only a short hash of the name, so the name is saved in the value
// too: a name made to land in another server's slot must not inherit that
// server's key or pin, nor replace or remove it. NAME: the "host:port" saved in
// the value, or NULL for a value saved before names were kept: that counts as
// this server's. Returns NAME if it is another server's, else NULL.
static const char *other_host(const char *name, const char *host, int port)
{
    char mine[80];
    if (!name) return NULL;
    snprintf(mine, sizeof(mine), "%s:%d", host, port);
    return strcmp(name, mine) ? name : NULL;
}

// The name in a known key's value, "SHA256:... host:port", or NULL.
static const char *known_name(const char *saved)
{
    const char *space = strchr(saved, ' ');
    return space ? space + 1 : NULL;
}

ssh_removal_t ssh_forget_host(const char *host, int port)
{
    char slot[16], v[160];
    host_slot(host, port, slot);
    if (!setting_get("sshhosts", slot, v, sizeof(v))) return SSH_NONE_SAVED;
    const char *other = other_host(known_name(v), host, port);
    if (other) {
        con_printf("Not changed: the known key of %s is saved in the same place.\n",
                   harmless(other));
        return SSH_OTHERS_IN_SLOT;
    }
    return setting_set("sshhosts", slot, NULL) ? SSH_REMOVED : SSH_REMOVE_FAILED;
}

// `host known`: one line per saved known key ("SHA256:... host:port") and pin
// (the key type before that). Whoever had the Tab5 for a while could have
// changed the flash, so its values are shown like text from a server, and none
// is taken to have the form it should.
static int s_listed;
static bool s_listing_pins;
static void list_known(const char *slot, const char *value)
{
    const char *space = s_listing_pins ? strchr(value, ' ') : NULL;
    const char *fp = space ? space + 1 : value;
    const char *name = known_name(fp);
    char key[80];
    snprintf(key, sizeof(key), "%.*s", (int)(name ? name - 1 - fp : 79), fp);
    con_printf("  %-24s", name ? harmless(name) : "(saved before names were kept)");
    con_printf("  %s%s\n", harmless(key), s_listing_pins ? "  pinned" : "");
    s_listed++;
}

void ssh_list_known(void)
{
    s_listed = 0;
    con_printf("Server keys this Tab5 knows:\n");
    s_listing_pins = false;
    setting_each("sshhosts", list_known);
    s_listing_pins = true;
    setting_each("sshpins", list_known);
    if (!s_listed) con_printf("  none yet\n");
    con_printf(C_DIM "  forget-host HOST forgets a key, host unpin HOST a pin" C_0 "\n");
}

/* ---- Pinned keys --------------------------------------------------------- */
// Saved as "TYPE SHA256:... host:port" under the same slot as the known key. The
// name tells whose pin it is (see other_host()), and `host` shows it.
// pin_read() reads whatever pin is in the slot of host:port. OTHER: the name of
// the server it belongs to if that is another one, else "".
static bool pin_read(const char *host, int port, char type[32], char fp[64], char other[80])
{
    char slot[16], v[160];
    int end = 0;
    host_slot(host, port, slot);
    other[0] = '\0';
    if (!setting_get("sshpins", slot, v, sizeof(v))) return false;
    if (sscanf(v, "%31s %63s %n", type, fp, &end) != 2) return false;
    const char *name = other_host(v[end] ? v + end : NULL, host, port);
    if (name) snprintf(other, 80, "%s", name);
    return true;
}

static bool pin_get(const char *host, int port, char type[32], char fp[64])
{
    char other[80];
    return pin_read(host, port, type, fp, other) && !other[0];
}

// True if the slot of host:port holds another server's pin, after saying so.
static bool slot_taken(const char *host, int port)
{
    char type[32], fp[64], other[80];
    if (!pin_read(host, port, type, fp, other) || !other[0]) return false;
    con_printf("Not changed: the pin of %s is saved in the same place.\n", harmless(other));
    return true;
}

bool ssh_pinned(const char *host, int port)
{
    char type[32], fp[64];
    return pin_get(host, port, type, fp);
}

// KEY: the base64 part of a public key line, or its SHA256 fingerprint.
bool ssh_pin_host(const char *host, int port, const char *type, const char *key)
{
    const enum ssh_keytypes_e kt = ssh_key_type_from_name(type);
    char fp[64] = "", slot[16], v[160];
    if (kt != SSH_KEYTYPE_ED25519 && kt != SSH_KEYTYPE_ECDSA_P256 && kt != SSH_KEYTYPE_ECDSA_P384 &&
        kt != SSH_KEYTYPE_ECDSA_P521 && kt != SSH_KEYTYPE_RSA) {
        con_printf("Unknown key type. Use the first word of the key, like ssh-ed25519.\n");
        return false;
    }
    if (!strncmp(key, "SHA256:", 7)) {
        const size_t n = strlen(key);
        bool good = n == 50;
        for (size_t i = 7; good && i < n; i++) good = isalnum((unsigned char)key[i]) || key[i] == '+' || key[i] == '/';
        if (good) snprintf(fp, sizeof(fp), "%s", key);
    } else {
        ssh_key k = NULL;
        unsigned char *hash = NULL;
        size_t len = 0;
        if (ssh_pki_import_pubkey_base64(key, kt, &k) == SSH_OK &&
            ssh_get_publickey_hash(k, SSH_PUBLICKEY_HASH_SHA256, &hash, &len) == SSH_OK) {
            char *f = ssh_get_fingerprint_hash(SSH_PUBLICKEY_HASH_SHA256, hash, len);
            if (f) snprintf(fp, sizeof(fp), "%s", f);
            ssh_string_free_char(f);
            ssh_clean_pubkey_hash(&hash);
        }
        ssh_key_free(k);
    }
    if (!fp[0]) {
        con_printf("That is not a %s key or a SHA256:... fingerprint.\n", type);
        return false;
    }
    if (slot_taken(host, port)) return false;
    host_slot(host, port, slot);
    snprintf(v, sizeof(v), "%s %s %s:%d", ssh_key_type_to_char(kt), fp, host, port);
    if (!setting_set("sshpins", slot, v)) {
        con_not_saved();
        return false;
    }
    con_printf("Pinned: %s port %d must show %s %s\n", host, port, ssh_key_type_to_char(kt), fp);
    return true;
}

ssh_removal_t ssh_unpin_host(const char *host, int port)
{
    char slot[16];
    if (slot_taken(host, port)) return SSH_OTHERS_IN_SLOT;
    if (!ssh_pinned(host, port)) return SSH_NONE_SAVED;
    host_slot(host, port, slot);
    return setting_set("sshpins", slot, NULL) ? SSH_REMOVED : SSH_REMOVE_FAILED;
}

// A known key is saved as "SHA256:... host:port" (see other_host()). Keys saved
// before names were kept are only "SHA256:..."; they get the name when used.
static bool save_known(const char *slot, const char *fp, const ssh_target_t *t)
{
    char v[160];
    snprintf(v, sizeof(v), "%s %s:%d", fp, t->host, t->port);
    return setting_set("sshhosts", slot, v);
}

// Is the server the one we know? Pinned: its key must be the pinned one.
// Known: it must be the saved one. New: ask, and save it if you say yes and
// the keys aren't locked.
// False: don't go on (no password or key has been offered yet).
static bool check_host(ssh_session s, const ssh_target_t *t)
{
    ssh_key key = NULL;
    unsigned char *hash = NULL;
    size_t len = 0;
    if (ssh_get_server_publickey(s, &key) != SSH_OK) return false;
    const int rc = ssh_get_publickey_hash(key, SSH_PUBLICKEY_HASH_SHA256, &hash, &len);
    const char *type = ssh_key_type_to_char(ssh_key_type(key));
    char fp[80] = "", known[160], slot[16];
    const char *other = NULL;
    if (rc == SSH_OK) {
        char *f = ssh_get_fingerprint_hash(SSH_PUBLICKEY_HASH_SHA256, hash, len);
        if (f) snprintf(fp, sizeof(fp), "%s", f);
        ssh_string_free_char(f);
        ssh_clean_pubkey_hash(&hash);
    }
    bool ok = false;
    char pin_type[32], pin_fp[64];
    host_slot(t->host, t->port, slot);
    const bool have_known = setting_get("sshhosts", slot, known, sizeof(known));
    // With the keys locked, anyone may be at the console: a key they say yes to
    // counts for this connection only. Saved, it would be trusted without a
    // question when the owner connects.
    const bool may_save = vault_state() != VAULT_LOCKED;
    if (have_known) other = other_host(known_name(known), t->host, t->port);
    if (!fp[0]) {
        con_printf(C_ERR "could not read the server's key" C_0 "\n");
    } else if (pin_get(t->host, t->port, pin_type, pin_fp)) {
        ok = !strcmp(type, pin_type) && !strcmp(fp, pin_fp);
        if (!ok)
            con_printf("\n" C_ERR "NOT THE PINNED KEY" C_0 " - not connecting.\n"
                       "  pinned: %s %s\n  shown:  %s %s\n"
                       "Only if you know the server got a new key: host unpin %s%s\n",
                       pin_type, pin_fp, type, fp, t->host, t->port != 22 ? " (with :port)" : "");
    } else if (have_known && !other) {
        char *name = strchr(known, ' ');
        if (name) *name = '\0'; // only the key is compared and shown
        ok = strcmp(known, fp) == 0;
        if (ok && !name && may_save)
            save_known(slot, fp, t); // saved before names were kept: add it
        if (!ok) {
            con_printf("\n" C_ERR "THE SERVER'S KEY HAS CHANGED" C_0 " - not connecting.\n"
                       "Either the server was reinstalled, or something is pretending to be it.\n"
                       "  saved: %s\n  now:   %s\n"
                       "If you expected this: forget-host %s", known, fp, t->host);
            if (t->port != 22) con_printf(":%d", t->port);
            con_printf("\n");
        }
    } else {
        char answer[8];
        con_printf("First connection to %s. Its %s key is\n  " C_HI "%s" C_0 "\n", t->host, type, fp);
        if (con_ask("Trust it and continue? (yes/no) ", answer, sizeof(answer), false) && (answer[0] | 32) == 'y') {
            if (!may_save)
                con_printf("Not saved, because the keys are locked (see: passphrase). You will be "
                           "asked again.\n");
            else if (other)
                con_printf("It can't be saved: %s has its place. You will be asked again.\n", other);
            else if (!save_known(slot, fp, t)) {
                con_not_saved();
                con_printf("So you will be asked again.\n");
            }
            ok = true;
        }
    }
    ssh_key_free(key);
    return ok;
}

/* ---- End a session ------------------------------------------------------- */
// Ends the session and frees everything, also the socket.
// The socket must be closed exactly once. Closed twice, the second close() may
// hit a socket another task has opened since under the same number; not closed,
// every session keeps one, and after a few (the Tab5 has 10) no connection can
// be made until a restart. ssh_disconnect() can't be used for that: it forgets
// a socket it was given without closing it, unless sending its goodbye fails,
// and then it closes it, and afterwards there is no telling which happened.
// ssh_free() closes the socket if libssh still holds it, and libssh lets go of
// it whenever it closes it itself (a reset, a failed write). So no goodbye
// message: the server sees the connection close, which ends the session as well.
static void hang_up(ssh_session s, ssh_channel ch)
{
    if (ch) {
        ssh_channel_close(ch);
        ssh_channel_free(ch);
    }
    ssh_free(s);
}

/* ---- Log in -------------------------------------------------------------- */
// The login runs in libssh's non-blocking mode, and we call again while it says
// SSH_AUTH_AGAIN. In blocking mode a hostile server can hang us for good: with
// more than 256 prompts libssh drops the packet and goes on waiting for it, and
// neither Ctrl+C nor the timeout would end that. Here we can stop by ourselves.
#ifndef LOGIN_S // test/ssh.sh makes it shorter
#define LOGIN_S 30 // for one step of the login, not counting the time the user takes to type
#endif

// Waits a little. False (after saying why) when the login has to stop.
static bool login_wait(ssh_session s, int64_t since)
{
    const char *why = NULL;
    if (ssh_get_error_code(s) == SSH_FATAL) why = harmless(ssh_get_error(s));
    else if (now_ms() - since > LOGIN_S * 1000) why = "The server doesn't go on with the login.";
    else {
        key_event_t k; // sleeps up to 20 ms, which keeps the processor free
        if (keys_get(&k, 20) && k.code == KEY_CHAR && (k.mods & MOD_CTRL) && (k.cp | 32) == 'c') why = "Stopped.";
        else return true;
    }
    con_printf(C_ERR "%s" C_0 "\n", why);
    return false;
}

// One libssh login call, repeated while it is not done. Stopped: SSH_AUTH_ERROR.
// ({ ... }) is a GCC "statement expression": a block whose last line is its value.
#define AUTH(s, call)                            \
    ({                                           \
        const int64_t since_ = now_ms();         \
        int rc_;                                 \
        while ((rc_ = (call)) == SSH_AUTH_AGAIN) \
            if (!login_wait(s, since_)) {        \
                rc_ = SSH_AUTH_ERROR;            \
                break;                           \
            }                                    \
        moved();                                 \
        rc_;                                     \
    })

// The server asks, we answer: usually one question for a password or a code.
static int ask_interactive(ssh_session s)
{
    char secret[128];
    int rc = AUTH(s, ssh_userauth_kbdint(s, NULL, NULL));
    for (int round = 0; rc == SSH_AUTH_INFO && round < 20; round++) {
        const int n = ssh_userauth_kbdint_getnprompts(s);
        for (int i = 0; i < n; i++) {
            char echo = 0;
            const char *q = ssh_userauth_kbdint_getprompt(s, i, &echo);
            const bool answered = con_ask(q ? harmless(q) : "? ", secret, sizeof(secret), !echo);
            keys_scrub(); // the key queue keeps what was typed until it is written over
            if (answered) ssh_userauth_kbdint_setanswer(s, i, secret);
            // Also after Ctrl+C: con_ask() types into SECRET, so what was typed until then is in it
            wipe(secret, sizeof(secret));
            if (!answered) return SSH_AUTH_ERROR;
        }
        rc = AUTH(s, ssh_userauth_kbdint(s, NULL, NULL));
    }
    return rc == SSH_AUTH_INFO ? SSH_AUTH_ERROR : rc;
}

// Some servers want two proofs: then the first one gives SSH_AUTH_PARTIAL, and
// the list of what they accept next has changed. *why is set when it fails.
static bool login(ssh_session s, const ssh_target_t *t, ssh_result_t *why)
{
    int rc = AUTH(s, ssh_userauth_none(s, NULL)); // also tells us which methods the server accepts
    bool key_tried = false;
    *why = SSH_REFUSED;
    for (int wrong = 0, steps = 0; wrong < 3 && steps < 12; steps++) {
        if (rc == SSH_AUTH_SUCCESS) return true;
        if (rc == SSH_AUTH_ERROR) return false;
        const int methods = ssh_userauth_list(s, NULL);
        if (methods & SSH_AUTH_METHOD_PUBLICKEY && !key_tried) {
            key_tried = true;
            ssh_key key = load_key(false);
            if (key) {
                // Ask first whether it would take this key. If it would and then
                // refuses the signature, the fault is ours, not the server's:
                // the trial of a new version (update.c) must see the difference.
                // Only the server whose key we checked can say so: everything
                // after the key exchange is protected by it.
                rc = AUTH(s, ssh_userauth_try_publickey(s, NULL, key));
                if (rc == SSH_AUTH_SUCCESS && (rc = AUTH(s, ssh_userauth_publickey(s, NULL, key))) == SSH_AUTH_DENIED) {
                    con_printf(C_ERR "The server takes this Tab5's key, but not its signature." C_0 "\n");
                    *why = SSH_SIGNATURE_REFUSED;
                    ssh_key_free(key);
                    return false;
                }
                ssh_key_free(key);
            } else if (vault_state() == VAULT_LOCKED) {
                con_printf(C_DIM "This Tab5's key is locked, see: passphrase" C_0 "\n");
            }
            continue;
        }
        if (methods & SSH_AUTH_METHOD_PASSWORD) {
            char prompt[128], secret[128];
            snprintf(prompt, sizeof(prompt), "%s@%s's password: ", t->user, t->host);
            const bool answered = con_ask(prompt, secret, sizeof(secret), true);
            keys_scrub(); // the key queue keeps what was typed until it is written over
            if (answered) rc = AUTH(s, ssh_userauth_password(s, NULL, secret));
            wipe(secret, sizeof(secret)); // also a password half typed before Ctrl+C
            if (!answered) return false;
        } else if (methods & SSH_AUTH_METHOD_INTERACTIVE) {
            rc = ask_interactive(s);
        } else {
            con_printf("This server only accepts keys. Type " C_HI "key" C_0 " to see this Tab5's key.\n");
            return false;
        }
        if (rc == SSH_AUTH_DENIED) {
            wrong++;
            con_printf("Permission denied.\n");
        }
    }
    return false;
}

/* ---- The TCP connection --------------------------------------------------- */
// Opened here rather than by libssh, whose own code for it stumbles over lwIP.
// A TCP connection to host:port, or -1 after saying why. A non-blocking
// connect() and select() let us give up after timeout_s seconds.
static int open_connection(const char *host, int port, int timeout_s)
{
    char service[8];
    snprintf(service, sizeof(service), "%d", port);
    const struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, service, &hints, &res) != 0 || !res) {
        con_printf(C_ERR "%s: name not found" C_0 "\n", host);
        return -1;
    }
    moved();
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    int err = fd < 0 ? errno : 0;
    if (!err) {
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK); // so that we can give up in time
        if (connect(fd, res->ai_addr, res->ai_addrlen) != 0 && (err = errno) == EINPROGRESS) {
            fd_set w;
            FD_ZERO(&w);
            FD_SET(fd, &w);
            struct timeval tv = {.tv_sec = timeout_s};
            socklen_t len = sizeof(err);
            if (select(fd + 1, NULL, &w, NULL, &tv) <= 0) err = ETIMEDOUT;
            else getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
        }
    }
    freeaddrinfo(res);
    if (err) {
        con_printf(C_ERR "%s port %d: %s" C_0 "\n", host, port,
                   err == ETIMEDOUT ? "no answer (is it on, and does its firewall allow SSH?)"
                   : err == ECONNREFUSED || err == ECONNRESET ? "connection refused (no SSH server there?)" : strerror(err));
        if (fd >= 0) close(fd);
        return -1;
    }
    moved();
    const int on = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on)); // send every key at once
    return fd;
}

/* ---- What the server may ask of us ----------------------------------------- */
// Servers can ask a client to open channels to it (forwarded ports, X11, an
// agent) or send requests we don't know. We offer none of that. Without a
// callback libssh keeps each such message until the session ends, unanswered,
// and a hostile server could fill all memory with them, also during the
// unattended trial of a new version. 1: libssh answers "no" and frees it.
static int refuse(ssh_session s, ssh_message m, void *data) { return 1; }

// What libssh would offer by default and we don't want. A key exchange with
// 8192-bit Diffie-Hellman (group18), which a server may choose, keeps the Tab5
// busy for many seconds; only elliptic curves, and ML-KEM against future
// quantum computers. P-384, not the weaker P-256, is for servers that allow
// only NIST curves: those nearly always have both. Libssh leaves out what this
// build doesn't have (on the PC: ML-KEM).
#define KEY_EXCHANGES \
    "mlkem768x25519-sha256,curve25519-sha256,curve25519-sha256@libssh.org,ecdh-sha2-nistp384"
// Server keys: no certificates (we don't check them against an authority, so
// they would only add parsing) and no RSA with SHA-1. In libssh's own order,
// so that a server already trusted shows the same key as before.
#define HOST_KEYS "ssh-ed25519,ecdsa-sha2-nistp521,ecdsa-sha2-nistp384,ecdsa-sha2-nistp256,rsa-sha2-512,rsa-sha2-256"
// Ciphers and MACs: libssh's defaults today without aes192-ctr, written out so
// that a newer libssh can't add to them (CBC, SHA-1 and others it still knows).
#define CIPHERS                                                                    \
    "chacha20-poly1305@openssh.com,aes256-gcm@openssh.com,aes128-gcm@openssh.com," \
    "aes256-ctr,aes128-ctr"
#define MACS                                                       \
    "hmac-sha2-256-etm@openssh.com,hmac-sha2-512-etm@openssh.com," \
    "hmac-sha2-256,hmac-sha2-512"

/* ---- The session ---------------------------------------------------------- */
enum { LOST = -1, LEFT = -2, KILLED = -3 }; // or the exit status of what ran there, 0 and up

// The exit status the server reported for what ran there, KILLED for a
// signal, or LOST if it reported nothing.
static int how_it_ended(ssh_channel ch)
{
    uint32_t status = 0;
    char *signal = NULL;
    int core;
    if (ssh_channel_get_exit_state(ch, &status, &signal, &core) != SSH_OK) return LOST; // it didn't say
    const bool killed = signal != NULL;
    ssh_string_free_char(signal);
    return killed ? KILLED : (int)(status & 0xff);
}

/* ---- Push-to-talk -------------------------------------------------------- */
// In a session to the voice host (voice_host_is()), Ctrl+Space held on the
// Tab5's keyboard sends the microphone to the hub. The sound goes on a second
// channel of this session, running `voice` there (the hub's forced command
// pipes it into Claude Code's microphone); meta+k on the terminal's channel
// tells Claude Code to listen. talk.c says when, voice.c records.
typedef struct {
    ssh_channel ch; // the `voice` channel, opened at the first press, open until the end
    bool refused;   // the hub refused it (or its command ended): not asked again in this session
    bool held;      // Ctrl and the space bar were down at the last round (talk_pressed())
    talk_t talk;
} voice_t;

// Ctrl+Space is held, and the Tab5 isn't locked. The session goes on under the
// lock screen, and so does the keymap: without the second check, whoever finds
// a locked Tab5 could open the microphone.
static bool talk_held(void)
{
    return keymap_talk_held() && !keys_locked();
}

static void voice_close(voice_t *v)
{
    voice_stop();
    if (v->ch) {
        ssh_channel_close(v->ch);
        ssh_channel_free(v->ch);
    }
    *v = (voice_t){0};
}

// The hub said no, or its end of the channel went away.
static void voice_refuse(voice_t *v)
{
    voice_refused();
    if (v->ch) {
        ssh_channel_close(v->ch);
        ssh_channel_free(v->ch);
    }
    v->ch = NULL;
    v->refused = true;
    v->talk = (talk_t){0};
}

// Ctrl and the space bar went down. The microphone opens at once: its first 300 ms
// are dropped, while the channel is opened (one round trip).
static void talk_press(ssh_session s, voice_t *v)
{
    if (v->refused) {
        voice_refused(); // the status bar says so again
        return;
    }
    voice_start();
    // Locked since talk_held()? The lock's own voice_stop() may have come before the start.
    if (keys_locked()) {
        voice_stop();
        return;
    }
    talk_begin(&v->talk, (uint32_t)now_ms());
    if (v->ch) return;
    v->ch = ssh_channel_new(s);
    if (!v->ch || ssh_channel_open_session(v->ch) != SSH_OK ||
        ssh_channel_request_exec(v->ch, "voice") != SSH_OK)
        voice_refuse(v);
}

// Each round while the session runs: the press, meta+k when it is due, the end
// of talking, and the sound that has come. Writes only as much as the hub can take now
// (its window): a blocking write would hold up the meta+k that keep it
// listening. What doesn't go stays in voice.c's ring, which drops the oldest.
// What the hub's side prints on the channel is read and thrown away.
// sound: pump_rounds()' buffer, free at this point of the round.
static bool talk_round(ssh_session s, voice_t *v, ssh_channel term, char *sound, size_t cap)
{
    bool busy = false;
    const bool held = talk_held();
    if (talk_pressed(&v->held, held)) talk_press(s, v);
    const int due = talk_step(&v->talk, (uint32_t)now_ms(), held, voice_live());
    if (due < 0) voice_stop();
    if (due > 0) ssh_channel_write(term, TALK_KEY, 2);
    busy = due != 0;
    if (!v->ch) return busy;
    while (ssh_channel_read_nonblocking(v->ch, sound, cap, 0) > 0 ||
           ssh_channel_read_nonblocking(v->ch, sound, cap, 1) > 0) {
    }
    if (ssh_channel_is_closed(v->ch) || ssh_channel_is_eof(v->ch)) {
        voice_refuse(v);
        return true;
    }
    const uint32_t room = ssh_channel_window_size(v->ch);
    const size_t n = voice_take(sound, room < cap ? room : cap);
    if (n && ssh_channel_write(v->ch, sound, n) == SSH_ERROR) voice_refuse(v);
    return busy || n;
}

// The session itself: server text to the terminal, keys to the server, and a
// keepalive when it is quiet. Returns how it ended (see the enum above).
// buf is static: 8 KB would be a large share of the shell task's stack.
// voice_here: the session goes to the voice host (see Push-to-talk above).
static int pump_rounds(ssh_session s, ssh_channel ch, bool voice_here, voice_t *v)
{
    static char buf[8192];
    int rows, cols, r, c;
    int64_t heard = now_ms();
    term_get_size(&rows, &cols);
    for (;;) {
        bool busy = false;
        // Text from the server. A few rounds at most, so keys (Ctrl+C!) still
        // get through while something floods the screen.
        for (int i = 0; i < 4; i++) {
            int n = ssh_channel_read_nonblocking(ch, buf, sizeof(buf), 0);
            // Its error output (stderr), when there is nothing else: shown the
            // same way. With a terminal there it usually comes with the rest,
            // but a server may send it apart, and libssh reports the end only
            // once that has been read too.
            if (n == 0 || n == SSH_EOF) n = ssh_channel_read_nonblocking(ch, buf, sizeof(buf), 1);
            if (n == SSH_ERROR) return LOST;
            if (n <= 0) break;
            term_write(buf, n);
            heard = now_ms();
            busy = true;
        }
        if (ssh_channel_is_closed(ch) || ssh_channel_is_eof(ch)) return how_it_ended(ch);
        // Keys, and the terminal's own answers to queries
        key_event_t k;
        while (keys_get(&k, busy ? 0 : 10)) {
            if (k.code == KEY_DISCONNECT) return LEFT;
            busy = true;
            if (voice_here) {
                if (talk_holds_back(&k)) continue; // only push-to-talk sends ESC k here
                if (talk_swallows(&v->talk, &k, talk_held())) continue; // push-to-talk's own key
            }
            term_key(&k);
        }
        if (voice_here && talk_round(s, v, ch, buf, sizeof(buf))) busy = true;
        // A failed write alone is no reason to end. Servers send the last text
        // and the end of the session at once, and libssh, once it has the end,
        // refuses to send while there is still text to show: a key typed then,
        // or the terminal's answer to that text, would cut off the rest.
        // A dead connection shows in ssh_is_connected(), anything else makes
        // the next read fail, so the session still ends.
        size_t n;
        while ((n = term_read_output(buf, sizeof(buf))) > 0) {
            if (ssh_channel_write(ch, buf, n) == SSH_ERROR && !ssh_is_connected(s)) return LOST;
            busy = true;
        }
        term_get_size(&r, &c); // the font size was changed
        if (r != rows || c != cols) {
            rows = r;
            cols = c;
            ssh_channel_change_pty_size(ch, cols, rows);
        }
        // Also keeps routers from dropping a quiet connection. Its result says
        // nothing, but no answer takes as long as we are willing to wait.
        if (now_ms() - heard > QUIET_S * 1000) {
            heard = now_ms();
            ssh_send_keepalive(s);
            if (!ssh_is_connected(s) || now_ms() - heard >= ANSWER_S * 1000 - 500) return LOST;
            heard = now_ms();
        }
    }
}

static int pump(ssh_session s, ssh_channel ch, bool voice_here)
{
    voice_t v = {0};
    const int ended = pump_rounds(s, ch, voice_here, &v);
    voice_close(&v); // also when the session broke off while you talked
    return ended;
}

// Connected, the right server, logged in. Otherwise NULL, and *why says whether
// trying again later makes sense.
static ssh_session log_in_to(const ssh_target_t *t, ssh_result_t *why)
{
    *why = SSH_REFUSED;
    if (!library_ready()) return NULL;
    *why = SSH_UNREACHABLE;
    con_printf(C_DIM "Connecting to %s port %d..." C_0 "\n", t->host, t->port);
    socket_t fd = open_connection(t->host, t->port, 10);
    if (fd < 0) return NULL;
    *why = SSH_LOST;
    ssh_session s = ssh_new();
    if (!s) { close(fd); return NULL; }
    const long timeout_s = 15;
    const bool process_config = false;
    ssh_options_set(s, SSH_OPTIONS_PROCESS_CONFIG, &process_config);
    ssh_options_set(s, SSH_OPTIONS_HOST, t->host);
    ssh_options_set(s, SSH_OPTIONS_PORT, &t->port);
    ssh_options_set(s, SSH_OPTIONS_USER, t->user);
    ssh_options_set(s, SSH_OPTIONS_TIMEOUT, &timeout_s);
    ssh_options_set(s, SSH_OPTIONS_FD, &fd); // from now on hang_up() closes it
    // What we offer. If libssh refuses one of these lists it keeps its own
    // defaults instead, so that stops the login (0 is success, -1 failure).
    int refused = ssh_options_set(s, SSH_OPTIONS_KEY_EXCHANGE, KEY_EXCHANGES);
    char pin_type[32], pin_fp[64];
    if (pin_get(t->host, t->port, pin_type, pin_fp)) // offer only the pinned type: no falling back to another key
        refused |=
            ssh_options_set(s, SSH_OPTIONS_HOSTKEYS,
                            strcmp(pin_type, "ssh-rsa") ? pin_type : "rsa-sha2-512,rsa-sha2-256");
    else
        refused |= ssh_options_set(s, SSH_OPTIONS_HOSTKEYS, HOST_KEYS);
    refused |= ssh_options_set(s, SSH_OPTIONS_CIPHERS_C_S, CIPHERS) |
               ssh_options_set(s, SSH_OPTIONS_CIPHERS_S_C, CIPHERS);
    refused |= ssh_options_set(s, SSH_OPTIONS_HMAC_C_S, MACS) |
               ssh_options_set(s, SSH_OPTIONS_HMAC_S_C, MACS);
    ssh_set_message_callback(s, refuse, NULL);

    // Only tried when libssh took our lists; moved() marks that the slow part is over.
    bool connected = false;
    if (!refused) {
        connected = ssh_connect(s) == SSH_OK;
        moved();
    }
    if (refused) {
        con_printf(C_ERR "%s" C_0 "\n", harmless(ssh_get_error(s)));
        *why = SSH_REFUSED;
    } else if (!connected) {
        con_printf(C_ERR "%s" C_0 "\n", harmless(ssh_get_error(s)));
        // Closed before it even said it speaks SSH: as if nobody were there
        // (a server that is full, or a firewall). After that, it is the key
        // exchange that failed.
        if (!ssh_get_serverbanner(s)) *why = SSH_UNREACHABLE;
    } else if (!check_host(s, t)) {
        *why = SSH_REFUSED;
    } else if (ssh_set_blocking(s, 0), !login(s, t, why)) {
        if (!ssh_is_connected(s)) *why = SSH_LOST;
        con_printf(C_ERR "Not logged in." C_0 "\n");
    } else {
        ssh_set_blocking(s, 1); // the rest relies on blocking calls
        const long answer_s = ANSWER_S;
        ssh_options_set(s, SSH_OPTIONS_TIMEOUT, &answer_s);
        return s;
    }
    hang_up(s, NULL);
    return NULL;
}

// An interactive session (app.h). It asks the server for a terminal of our
// size, then hands over to pump() until it ends.
ssh_result_t ssh_run(const ssh_target_t *t, const char *command)
{
    ssh_result_t result;
    ssh_session s = log_in_to(t, &result);
    if (!s) return result;
    result = SSH_LOST;
    bool started = false;
    int rows, cols;
    term_get_size(&rows, &cols);
    ssh_channel ch = ssh_channel_new(s);
    if (ch && ssh_channel_open_session(ch) == SSH_OK) {
        ssh_channel_request_env(ch, "COLORTERM", "truecolor"); // many servers ignore these two
        ssh_channel_request_env(ch, "LANG", "C.UTF-8");
        // Terminal modes: only the line speed (38400), the rest as the
        // server likes it. (libssh would copy our serial port's modes.)
        static const unsigned char MODES[] = {128, 0, 0, 0x96, 0, 129, 0, 0, 0x96, 0, 0};
        started = ssh_channel_request_pty_size_modes(ch, "xterm-256color", cols, rows, MODES, sizeof(MODES)) == SSH_OK &&
                  (command ? ssh_channel_request_exec(ch, command) : ssh_channel_request_shell(ch)) == SSH_OK;
    }
    if (!started) {
        con_printf(C_ERR "%s" C_0 "\n", harmless(ssh_get_error(s)));
    } else {
        char label[112];
        if (t->label[0]) snprintf(label, sizeof(label), "ssh %s", t->label); // as the user typed it
        else snprintf(label, sizeof(label), "ssh %s@%s", t->user, t->host);
        status_left(label);
        term_discard_output();
        const int status = pump(s, ch, voice_host_is(t));
        term_reset();
        status_left("");
        if (status == LOST) {
            con_printf("\n" C_ERR "Connection lost%s%s" C_0 "\n", ssh_is_connected(s) ? "" : ": ", ssh_is_connected(s) ? "." : harmless(ssh_get_error(s)));
        } else if (status == LEFT) {
            result = SSH_ENDED;
            con_printf("\n" C_DIM "Disconnected." C_0 "\n");
        } else {
            result = status == 0 ? SSH_ENDED : SSH_FAILED;
            con_printf("\n" C_DIM "Connection to %s closed%s." C_0 "\n", t->host, status == KILLED ? ", the session was stopped there" : "");
        }
    }
    hang_up(s, ch);
    return result;
}

/* ---- What a command prints, as data --------------------------------------- */
// For update.c: what the command prints goes to take(), not to the screen.
ssh_result_t ssh_fetch(const ssh_target_t *t, const char *command, bool (*take)(void *ctx, const void *data, size_t n), void *ctx)
{
    static char buf[8192];
    ssh_result_t why;
    ssh_session s = log_in_to(t, &why);
    if (!s) return why;
    why = SSH_LOST; // until the command has ended, or we stop it
    ssh_channel ch = ssh_channel_new(s);
    // No terminal: it would change line endings, and an image has those too.
    const bool open = ch && ssh_channel_open_session(ch) == SSH_OK;
    if (open) moved();
    if (open && ssh_channel_request_exec(ch, command) == SSH_OK) {
        moved();
        for (int quiet = 0; quiet < 80;) { // give up after 20 silent seconds
            const int n = ssh_channel_read_timeout(ch, buf, sizeof(buf), 0, 250);
            if (n == SSH_ERROR) break;
            if (n > 0) {
                quiet = 0;
                moved();
                if (!take(ctx, buf, n)) { why = SSH_FAILED; break; }
            } else if (ssh_channel_read_nonblocking(ch, buf, sizeof(buf), 1) > 0) {
                // Error messages: not for us, the exit status says enough. Read
                // anyway, or libssh never reports the end. Not counted as
                // progress: there is no limit to how much of it may come.
                quiet = 0;
            } else if (ssh_channel_is_eof(ch)) {
                why = how_it_ended(ch) == 0 ? SSH_ENDED : SSH_FAILED;
                break;
            } else {
                quiet++;
            }
            key_event_t k;
            if (keys_get(&k, 0) && (k.code == KEY_DISCONNECT || (k.code == KEY_CHAR && (k.mods & MOD_CTRL) && (k.cp | 32) == 'c'))) {
                why = SSH_FAILED;
                break;
            }
        }
    }
    const char *error = ssh_get_error(s);
    if (why == SSH_LOST) con_printf(C_ERR "%s" C_0 "\n", harmless(error && *error ? error : "The server stopped answering."));
    hang_up(s, ch);
    moved(); // closing waits too
    return why;
}
