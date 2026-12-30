/*
 * PC test of main/shell.c, the console; run by test/run.sh (unit mode).
 *
 * shell.c is built unchanged, as on the Tab5: the headers in test/stubs stand
 * in for ESP-IDF and FreeRTOS, and this file stands in for every other file of
 * the app that shell.c calls (keyboard, screen, Wi-Fi, SSH, the vault ...).
 * Each fake does the least that makes sense, remembers how it was called, and
 * answers what the test set beforehand. The real clock_rule.c is linked.
 *
 * The test types: shell("host add pc u@pc.local" ENTER) runs shell_task() as
 * main.c would, with keys_get() handing out those keys one by one. When they
 * have all been typed, keys_get() jumps back here (longjmp), out of the
 * console's endless loop. Then the test looks at what the console printed
 * (s_out) and what the fakes were asked to do.
 *
 * What matters most here: every command that changes whom this Tab5 trusts
 * (saved hosts, pinned keys, `auto`, `claude`, locking, USB typing, the
 * passphrase) asks for the passphrase while the keys are locked, and does
 * nothing if it isn't given. And no input reaches a buffer too small for it:
 * run.sh builds this with AddressSanitizer, which stops at the first byte
 * written or read outside one.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app.h"
#include "ping.h"
#include "stubs.h"
#include "update.h"
#include "vault.h"
#include "vpn.h"

#define PASS "correct horse battery" // the fake vault's passphrase

/* ---- Keys ------------------------------------------------------------------ */
// A script of keys is a string. Printable characters are typed as they are,
// control characters 1..26 are Ctrl+letter (but \b, \t and \r), and these
// stand for the other keys. Each is a string of its own, so that "ab" LEFT "c"
// is never read as one longer \x escape.
#define ENTER      "\r"
#define TAB        "\t"
#define BS         "\b"
#define DEL        "\x7f"
#define NOKEY      "\x80" // a wait passes without a key
#define UP         "\x81"
#define DOWN       "\x82"
#define LEFT       "\x83"
#define RIGHT      "\x84"
#define HOME       "\x85"
#define END        "\x86"
#define ALT        "\x87" // the next character with Alt
#define CTRL_SHIFT "\x88" // the next letter with Ctrl and Shift
#define ESC        "\x89"
#define E_ACUTE    "\x8a" // a character outside ASCII
#define UNLOCKED   "\x8b" // a wait, in which the passphrase was typed on the lock screen
#define CTRL_A     "\x01"
#define CTRL_C     "\x03"
#define CTRL_D     "\x04"
#define CTRL_E     "\x05"
#define CTRL_K     "\x0b"
#define CTRL_L     "\x0c"
#define CTRL_U     "\x15"
#define CTRL_W     "\x17"

static void unlocked_elsewhere(void);
static const char *s_keys = "", *s_locked_keys = "";
static uint32_t s_quiet_ms;  // after the script: so long without a key, then the end
static uint32_t s_waits[64]; // the timeouts keys_get() was called with, in order
static int s_nwaits;
static jmp_buf s_end;               // where the end of a script goes back to
static int s_delays, s_delay_limit; // vTaskDelay() calls; stop after so many (0: never)

// One key from a script. false: a wait without a key.
static bool decode(const char **script, key_event_t *k)
{
    const unsigned char c = *(*script)++;
    *k = (key_event_t){.code = KEY_CHAR};
    switch (c) {
    case '\r': k->code = KEY_ENTER; break;
    case '\t': k->code = KEY_TAB; break;
    case '\b': k->code = KEY_BACKSPACE; break;
    case 0x7f: k->code = KEY_DEL; break;
    case 0x80: return false;
    case 0x81: k->code = KEY_UP; break;
    case 0x82: k->code = KEY_DOWN; break;
    case 0x83: k->code = KEY_LEFT; break;
    case 0x84: k->code = KEY_RIGHT; break;
    case 0x85: k->code = KEY_HOME; break;
    case 0x86: k->code = KEY_END; break;
    case 0x87:
        k->mods = MOD_ALT;
        k->cp = (unsigned char)*(*script)++;
        break;
    case 0x88:
        k->mods = MOD_CTRL | MOD_SHIFT;
        k->cp = toupper((unsigned char)*(*script)++);
        break;
    case 0x89: k->code = KEY_ESC; break;
    case 0x8a: k->cp = 0xe9; break;
    default:
        if (c < 0x20)
            k->mods = MOD_CTRL, k->cp = 'a' + c - 1;
        else
            k->cp = c;
    }
    return true;
}

bool keys_get(key_event_t *k, uint32_t timeout_ms)
{
    if (s_nwaits < 64) s_waits[s_nwaits++] = timeout_ms;
    if (!*s_keys) {
        if (s_quiet_ms < timeout_ms) longjmp(s_end, 1); // all typed: back to the test
        s_quiet_ms -= timeout_ms;
        stub_now_us += timeout_ms * 1000LL;
        return false;
    }
    if ((unsigned char)*s_keys == 0x8b) {
        s_keys++;
        unlocked_elsewhere();
    } else if (decode(&s_keys, k)) {
        return true;
    }
    stub_now_us += timeout_ms * 1000LL;
    return false;
}

bool keys_get_locked(key_event_t *k, uint32_t timeout_ms)
{
    if (!*s_locked_keys) longjmp(s_end, 1);
    if (decode(&s_locked_keys, k)) return true;
    stub_now_us += timeout_ms * 1000LL;
    return false;
}

static uint32_t s_idle_ms;
static bool s_keys_locked, s_usb_on = true, s_keyboard = true;
static int s_scrubs;
uint32_t keys_idle_ms(void)
{
    return s_idle_ms;
}
void keys_lock(bool on)
{
    s_keys_locked = on;
}
// voice.c: the lock stops the microphone (engage_lock())
static int s_voice_stops;
void voice_stop(void)
{
    s_voice_stops++;
}
void keys_scrub(void)
{
    s_scrubs++;
}
bool keys_usb_on(void)
{
    return s_usb_on;
}
static bool s_flash_broken; // nothing can be saved
bool keys_usb(bool on)
{
    s_usb_on = on;
    return !s_flash_broken;
}
bool keyboard_present(void)
{
    return s_keyboard;
}

/* ---- Terminal and screen ---------------------------------------------------- */
static char s_out[1 << 17]; // what the console printed, since out_clear()
static size_t s_out_len;
static size_t s_longest_write;
static int s_cols = 100;

static void out_clear(void)
{
    s_out_len = 0;
    s_out[0] = '\0';
}

void term_write(const char *data, size_t len)
{
    if (len > s_longest_write) s_longest_write = len;
    if (len > sizeof(s_out) - 1 - s_out_len) len = sizeof(s_out) - 1 - s_out_len;
    memcpy(s_out + s_out_len, data, len);
    s_out_len += len;
    s_out[s_out_len] = '\0';
}
void term_get_size(int *rows, int *cols)
{
    *rows = 30, *cols = s_cols;
}
void term_discard_output(void)
{
}

static char s_covers[1 << 16]; // every text screen_cover() showed, each followed by '|'
static bool s_covered;
static int s_flips, s_font_steps;
static bool s_font_ok = true;
void screen_cover(const char *text)
{
    s_covered = text != NULL;
    const size_t n = strlen(s_covers);
    snprintf(s_covers + n, sizeof(s_covers) - n, "%s|", text ? text : "(none)");
}
bool screen_font_step(int step, bool *saved)
{
    s_font_steps += step;
    if (saved) *saved = !s_flash_broken;
    return s_font_ok;
}
bool screen_flip(void)
{
    s_flips++;
    return !s_flash_broken;
}
const char *screen_font_name(void)
{
    return "medium";
}
void status_left(const char *text)
{
}

/* ---- Settings (board.c), the way NVS behaves ---------------------------------- */
// Keys and group names have 15 characters at most, strings 4000 bytes with
// their '\0', and a value too long for the caller's buffer is not read at all.
typedef struct {
    char ns[16], key[16], *value;
} setting_t;
static setting_t s_set[64];
static int s_nset;

static setting_t *find(const char *ns, const char *key)
{
    for (int i = 0; i < s_nset; i++)
        if (!strcmp(s_set[i].ns, ns) && !strcmp(s_set[i].key, key)) return &s_set[i];
    return NULL;
}

bool setting_get(const char *ns, const char *key, char *out, size_t cap)
{
    out[0] = '\0';
    const setting_t *s = strlen(key) > 15 ? NULL : find(ns, key);
    if (!s || strlen(s->value) + 1 > cap) return false;
    memcpy(out, s->value, strlen(s->value) + 1);
    return true;
}

bool setting_set(const char *ns, const char *key, const char *value)
{
    if (s_flash_broken || strlen(ns) > 15 || strlen(key) > 15) return false;
    setting_t *s = find(ns, key);
    if (!value) {
        if (s) {
            free(s->value);
            *s = s_set[--s_nset];
        }
        return true;
    }
    if (strlen(value) >= 4000) return false;
    if (!s) {
        if (s_nset == 64) return false;
        s = &s_set[s_nset++];
        snprintf(s->ns, sizeof(s->ns), "%s", ns);
        snprintf(s->key, sizeof(s->key), "%s", key);
    } else {
        free(s->value);
    }
    s->value = strdup(value);
    return true;
}

bool setting_clear(const char *ns)
{
    if (s_flash_broken) return false;
    for (int i = s_nset - 1; i >= 0; i--)
        if (!strcmp(s_set[i].ns, ns)) setting_set(ns, s_set[i].key, NULL);
    return true;
}

void setting_each(const char *ns, void (*fn)(const char *key, const char *value))
{
    for (int i = 0; i < s_nset; i++)
        if (!strcmp(s_set[i].ns, ns) && strlen(s_set[i].value) < 160)
            fn(s_set[i].key, s_set[i].value);
}

static int s_room_used = 412, s_room = 630; // s_room 0: no reading
bool setting_room(int *used, int *total)
{
    *used = s_room_used;
    *total = s_room;
    return s_room > 0;
}

#define NOT_SAVED "Could not save that: the settings memory is full (see troubleshooting)."
const char *setting_not_saved(void)
{
    return NOT_SAVED;
}

// The value, or NULL if there is none
static const char *get(const char *ns, const char *key)
{
    const setting_t *s = find(ns, key);
    return s ? s->value : NULL;
}

/* ---- board.c, update.c, ping.c, wifi_ui.c ------------------------------------- */
static bool s_settings_lost;
static battery_t s_battery;
static char s_tz[300];
static int s_update_checks, s_update_argc, s_wifi_screens;
static char s_update_args[8][256], s_pinged[300];
static bool s_trial;
static int s_wifi_gives = -1; // the Wi-Fi state after wifi_screen(); -1: unchanged

bool board_settings_were_reset(void)
{
    return s_settings_lost;
}
void board_log_stacks(const char *when)
{
}
battery_t board_battery(void)
{
    return s_battery;
}
bool board_set_tz(const char *tz)
{
    snprintf(s_tz, sizeof(s_tz), "%s", tz);
    setenv("TZ", tz, 1);
    tzset();
    return !s_flash_broken;
}
void update_trial_check(void)
{
    s_update_checks++;
}
bool update_on_trial(void)
{
    return s_trial;
}
static const char *s_signatures = "Ed25519 and ML-DSA-65"; // NULL: built without keys
const char *update_signatures(void)
{
    return s_signatures;
}
const char *update_version(void)
{
    return "20261219.120000";
}
void cmd_update(int argc, char **argv)
{
    s_update_argc = argc;
    for (int i = 0; i < argc; i++)
        snprintf(s_update_args[i], sizeof(s_update_args[i]), "%s", argv[i]);
}
void ping_run(const char *host)
{
    snprintf(s_pinged, sizeof(s_pinged), "%s", host);
}

/* ---- net.c -------------------------------------------------------------------- */
static net_info_t s_net = {.state = NET_UP, .ssid = "home", .ip = "192.0.2.10", .rssi = -60};
static bool s_net_wait_ok;
static clock_verdict_t s_news;
static int64_t s_news_net, s_news_then, s_refused_net;
static bool s_refused, s_take_ok;
static int s_takes;

net_info_t net_info(void)
{
    return s_net;
}
bool net_wait_up(uint32_t timeout_ms)
{
    if (s_net_wait_ok) s_net.state = NET_UP;
    return s_net_wait_ok;
}
clock_verdict_t net_time_news(int64_t *net, int64_t *then)
{
    const clock_verdict_t v = s_news;
    s_news = CLOCK_TAKE; // once
    *net = s_news_net;
    *then = s_news_then;
    return v;
}
bool net_time_refused(int64_t *net)
{
    *net = s_refused_net;
    return s_refused;
}
bool net_time_take(void)
{
    s_takes++;
    return s_take_ok;
}
void wifi_screen(void)
{
    s_wifi_screens++;
    if (s_wifi_gives >= 0) s_net.state = s_wifi_gives;
}

/* ---- ssh.c -------------------------------------------------------------------- */
static int s_runs, s_shown_keys, s_new_keys, s_forgets, s_known_lists;
static ssh_target_t s_ran;        // the last target of ssh_run()
static char s_command[1024];      // and its command; "(none)": a login shell
static ssh_result_t s_results[8]; // what each ssh_run() returns in turn, then SSH_ENDED
static int64_t s_session_us;      // how long each session lasts
static char s_pin[4][200];        // host, port, type and key of the last ssh_pin_host()
static char s_unpinned[100], s_forgot[100];
static bool s_pinned;
// What ssh_unpin_host() and ssh_forget_host() find. For another server's key in
// the slot, the real ones say whose; the fakes say it as they do.
static ssh_removal_t s_unpin_gives, s_forget_gives;

ssh_result_t ssh_run(const ssh_target_t *t, const char *command)
{
    s_ran = *t;
    snprintf(s_command, sizeof(s_command), "%s", command ? command : "(none)");
    stub_now_us += s_session_us;
    const int n = s_runs++;
    return n < 8 ? s_results[n] : SSH_ENDED;
}
ssh_result_t ssh_fetch(const ssh_target_t *t, const char *command,
                       bool (*take)(void *, const void *, size_t), void *ctx)
{
    return SSH_FAILED;
}
void ssh_show_key(void)
{
    s_shown_keys++;
}
void ssh_new_key(void)
{
    s_new_keys++;
}
ssh_removal_t ssh_forget_host(const char *host, int port)
{
    s_forgets++;
    snprintf(s_forgot, sizeof(s_forgot), "%s:%d", host, port);
    if (s_forget_gives == SSH_OTHERS_IN_SLOT)
        con_printf("Not changed: the known key of other.example:22 is saved in the same place.\n");
    return s_forget_gives;
}
bool ssh_pin_host(const char *host, int port, const char *type, const char *key)
{
    snprintf(s_pin[0], sizeof(s_pin[0]), "%s", host);
    snprintf(s_pin[1], sizeof(s_pin[1]), "%d", port);
    snprintf(s_pin[2], sizeof(s_pin[2]), "%s", type);
    snprintf(s_pin[3], sizeof(s_pin[3]), "%s", key);
    return true;
}
ssh_removal_t ssh_unpin_host(const char *host, int port)
{
    snprintf(s_unpinned, sizeof(s_unpinned), "%s:%d", host, port);
    if (s_unpin_gives == SSH_OTHERS_IN_SLOT)
        con_printf("Not changed: the pin of other.example:22 is saved in the same place.\n");
    return s_unpin_gives;
}
bool ssh_pinned(const char *host, int port)
{
    return s_pinned;
}
void ssh_list_known(void)
{
    s_known_lists++;
    con_printf("(the known keys)\n");
}

/* ---- vault.c: one passphrase, PASS ---------------------------------------------- */
static vault_state_t s_vault;
static bool s_damaged, s_protect_ok;
static int64_t s_wait_until_us; // wrong guesses: no try before then
static int s_unlocks, s_protects, s_offs, s_forgets_all, s_locks;
static char s_protected[300], s_tried[300];

vault_state_t vault_state(void)
{
    return s_damaged ? VAULT_LOCKED : s_vault;
}
bool vault_damaged(void)
{
    return s_damaged;
}
unsigned vault_wait_seconds(void)
{
    return stub_now_us < s_wait_until_us
               ? (unsigned)((s_wait_until_us - stub_now_us + 999999) / 1000000)
               : 0;
}
bool vault_unlock(const char *passphrase)
{
    s_unlocks++;
    snprintf(s_tried, sizeof(s_tried), "%s", passphrase);
    if (s_damaged || vault_wait_seconds() || strcmp(passphrase, PASS)) return false;
    if (s_vault == VAULT_LOCKED) s_vault = VAULT_OPEN;
    return true;
}
// The lock screen runs in its own task; here its effect is enough
static void unlocked_elsewhere(void)
{
    if (s_vault == VAULT_LOCKED) s_vault = VAULT_OPEN;
}
bool vault_lock(void)
{
    s_locks++;
    if (s_vault == VAULT_OFF) return false;
    s_vault = VAULT_LOCKED;
    return true;
}
bool vault_protect(const char *passphrase)
{
    s_protects++;
    snprintf(s_protected, sizeof(s_protected), "%s", passphrase);
    if (s_protect_ok) s_vault = VAULT_OPEN;
    return s_protect_ok;
}
bool vault_off(void)
{
    s_offs++;
    s_vault = VAULT_OFF;
    return true;
}
static bool s_forgot_last; // what `passphrase forget` deletes was gone by then
bool vault_forget(void)
{
    char v[8];
    s_forgets_all++;
    s_forgot_last = !setting_get("hosts", "hub", v, sizeof(v)) &&
                    !setting_get(MY_SETTINGS, "voice", v, sizeof(v)) &&
                    !setting_get(MY_SETTINGS, "update", v, sizeof(v));
    s_vault = VAULT_OFF;
    s_damaged = false;
    return true;
}
secret_t secret_get(const char *ns, const char *key, char *out, size_t cap)
{
    return SECRET_NONE;
}
bool secret_set(const char *ns, const char *key, const char *value)
{
    return false;
}

/* ---- vpn.c: the network behind the tunnel is 192.0.2.0/24 ------------------------- */
static vpn_state_t s_vpn;
static bool s_vpn_wait_ok, s_vpn_valid, s_vpn_set_ok;
static int s_vpn_restarts, s_vpn_sets;
static char s_vpn_args[4][300];
static secret_t s_vpn_psk = SECRET_NONE; // what vpn_psk() says
static int s_psk_sets;
static char s_psk_given[300]; // "(off)" for NULL

vpn_state_t vpn_state(void)
{
    return s_vpn;
}
bool vpn_wait_up(unsigned timeout_ms)
{
    if (s_vpn_wait_ok) s_vpn = VPN_UP;
    return s_vpn_wait_ok;
}
bool vpn_covers(const char *host)
{
    return !strncmp(host, "192.0.2.", 8);
}
bool vpn_public_key(char *out, size_t cap)
{
    if (s_vault == VAULT_LOCKED) return false;
    snprintf(out, cap, "%s", "OUR-PUBLIC-KEY");
    return true;
}
bool vpn_valid(const char *address, const char *peer_key, const char *endpoint, const char *network)
{
    return s_vpn_valid;
}
bool vpn_set(const char *address, const char *peer_key, const char *endpoint, const char *network)
{
    s_vpn_sets++;
    const char *a[4] = {address, peer_key, endpoint, network};
    for (int i = 0; i < 4; i++)
        snprintf(s_vpn_args[i], sizeof(s_vpn_args[i]), "%s", a[i]);
    return s_vpn_set_ok;
}
bool vpn_set_psk(const char *psk)
{
    s_psk_sets++;
    snprintf(s_psk_given, sizeof(s_psk_given), "%s", psk ? psk : "(off)");
    return s_vpn_set_ok;
}
secret_t vpn_psk(void)
{
    return s_vpn_psk;
}
void vpn_restart(void)
{
    s_vpn_restarts++;
}

/* ---- Running the console ------------------------------------------------------------ */
static void on_delay(TickType_t ticks)
{
    if (++s_delays == s_delay_limit) longjmp(s_end, 1);
    if (s_delays > 1000000) {
        printf("FAIL shell: waits for ever (vTaskDelay)\n");
        exit(1);
    }
}

static void on_restart(void)
{
    longjmp(s_end, 1);
}

// Everything as on a Tab5 that was just set up, without a passphrase.
static void reset(void)
{
    for (int i = 0; i < s_nset; i++)
        free(s_set[i].value);
    s_nset = 0;
    s_flash_broken = false;
    s_room_used = 412;
    s_room = 630;
    s_vault = VAULT_OFF;
    s_damaged = false;
    s_protect_ok = true;
    s_wait_until_us = 0;
    s_unlocks = s_protects = s_offs = s_forgets_all = s_locks = 0;
    s_protected[0] = s_tried[0] = '\0';
    s_net = (net_info_t){.state = NET_UP, .ssid = "home", .ip = "192.0.2.10", .rssi = -60};
    s_net_wait_ok = false;
    s_news = CLOCK_TAKE;
    s_refused = false;
    s_take_ok = true;
    s_takes = 0;
    s_wifi_gives = -1;
    s_wifi_screens = 0;
    s_vpn = VPN_NONE;
    s_vpn_wait_ok = s_vpn_valid = s_vpn_set_ok = true;
    s_vpn_restarts = s_vpn_sets = s_psk_sets = 0;
    s_vpn_psk = SECRET_NONE;
    s_psk_given[0] = '\0';
    s_runs = s_shown_keys = s_new_keys = s_forgets = s_known_lists = 0;
    memset(s_results, 0, sizeof(s_results));
    memset(&s_ran, 0, sizeof(s_ran));
    s_command[0] = s_forgot[0] = s_unpinned[0] = '\0';
    memset(s_pin, 0, sizeof(s_pin));
    s_session_us = 0;
    s_pinned = false;
    s_unpin_gives = SSH_NONE_SAVED;
    s_forget_gives = SSH_REMOVED;
    s_usb_on = s_keyboard = true;
    s_keys_locked = false;
    s_voice_stops = 0;
    s_scrubs = 0;
    s_idle_ms = 0;
    s_covers[0] = '\0';
    s_flips = s_font_steps = 0;
    s_font_ok = true;
    s_update_checks = s_update_argc = 0;
    s_pinged[0] = s_tz[0] = '\0';
    s_trial = s_settings_lost = false;
    s_battery = (battery_t){0};
    s_cols = 100;
    s_quiet_ms = 0;
    s_delay_limit = 0;
    con_questions(true);
}

// Starts the console as main.c does, types `keys`, and comes back when they
// have all been typed. A Tab5 with a passphrase asks for it at the start:
// with a locked vault, the keys begin with the answer to that.
static void shell(const char *keys)
{
    s_keys = keys;
    s_nwaits = 0;
    s_delays = 0;
    out_clear();
    if (!setjmp(s_end)) shell_task(NULL);
}

// Runs the lock task (which shell_task() asked for, and the fake didn't start)
// with these keys on the lock screen, for `rounds` turns of its loop at most.
static void lock_task(const char *keys, int rounds)
{
    s_locked_keys = keys;
    s_delays = 0;
    s_delay_limit = rounds;
    if (!setjmp(s_end)) stub_task_fn(NULL);
    s_delay_limit = 0;
}

static bool saw(const char *text)
{
    return strstr(s_out, text) != NULL;
}

// next was printed after first
static bool then_saw(const char *first, const char *next)
{
    const char *p = strstr(s_out, first);
    return p && strstr(p + strlen(first), next);
}

// shell_unlock(), as update.c calls it, with these keys to answer
static bool unlock_with(const char *keys)
{
    volatile bool ok = false;
    s_keys = keys;
    if (!setjmp(s_end)) ok = shell_unlock();
    return ok;
}

// How many times text was printed
static int count(const char *text)
{
    int n = 0;
    for (const char *p = s_out; (p = strstr(p, text)); p++)
        n++;
    return n;
}

static void fail(const char *what, const char *cond)
{
    printf("FAIL shell %s: %s\nThe console showed (\\e is ESC):\n", what, cond);
    const char *p = s_out_len > 4000 ? s_out + s_out_len - 4000 : s_out;
    for (; *p; p++) {
        if (*p == '\x1b')
            printf("\\e");
        else if (*p != '\r')
            putchar(*p);
    }
    printf("\n");
    exit(1);
}
#define CHECK(what, cond)                \
    do {                                 \
        if (!(cond)) fail(what, #cond);  \
        printf("ok   shell %s\n", what); \
    } while (0)

// A string of n copies of c, from a small pool that test lines are built in
static char *rep(char c, int n)
{
    static char pool[8][300];
    static int next;
    char *s = pool[next++ % 8];
    memset(s, c, n);
    s[n] = '\0';
    return s;
}

// A line typed at the prompt, built like printf()
static const char *line(const char *fmt, ...)
{
    static char pool[8][1024];
    static int next;
    char *s = pool[next++ % 8];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof(pool[0]), fmt, ap);
    va_end(ap);
    return s;
}

/* ---- The tests ------------------------------------------------------------------- */
static void test_start(void)
{
    reset();
    s_settings_lost = true;
    s_battery =
        (battery_t){.valid = true, .volts = 7.6f, .amps = -0.52f, .percent = 80, .charging = true};
    shell("");
    CHECK("start: greets with the board's details",
          saw("M5Stack Tab5, keyboard attached") && saw("ESP32-P4 rev 1.0, 2 cores, 360 MHz") &&
              saw("7.60 V, 0.52 A in, 4.0 W, 80 %, charging") && saw("20261219.120000"));
    CHECK("start: says when all settings were lost", saw("All settings were lost"));
    CHECK("start: the lock task gets 16 KB",
          stub_task_fn && !strcmp(stub_task_name, "lock") && stub_task_stack == 16384);
    CHECK("start: running", shell_running());
    CHECK("start: looks for an update trial at the prompt", s_update_checks == 1);
    CHECK("start: no passphrase, nothing asked", !saw("Passphrase:"));

    reset();
    s_vault = VAULT_LOCKED;
    shell(PASS ENTER);
    CHECK("start: asks for the passphrase",
          saw("Passphrase: ") && saw("Unlocked.") && s_vault == VAULT_OPEN);
    CHECK("start: the passphrase is not shown", !saw(PASS) && s_scrubs >= 1);

    reset();
    s_vault = VAULT_LOCKED;
    shell(CTRL_C);
    CHECK("start: Ctrl+C leaves the keys locked",
          saw("The keys stay locked") && s_vault == VAULT_LOCKED);

    reset();
    s_vault = VAULT_LOCKED;
    shell(ENTER "wrong one" ENTER PASS ENTER);
    CHECK("start: an empty passphrase asks again, a wrong one says so",
          count("Passphrase: ") >= 3 && saw("That is not it.") && saw("Unlocked.") &&
              s_unlocks == 2);

    // A pause at the start brings up the lock screen over "Passphrase:", and the
    // passphrase is typed there. The prompt underneath is still waiting: the
    // next line typed into it is not a guess.
    reset();
    s_vault = VAULT_LOCKED;
    shell(UNLOCKED "hostname" ENTER "help" ENTER);
    CHECK("start: unlocked on the lock screen, the line typed after is no guess",
          s_unlocks == 0 && !saw("That is not it.") && saw("Already unlocked") &&
              !saw("hostname") && then_saw("Already unlocked", "this list"));
    reset();
    s_vault = VAULT_LOCKED;
    shell(UNLOCKED CTRL_C "help" ENTER);
    CHECK("start: unlocked on the lock screen, then Ctrl+C",
          s_unlocks == 0 && !saw("The keys stay locked") && !saw("Already unlocked") &&
              saw("this list"));

    reset();
    s_vault = VAULT_LOCKED;
    s_wait_until_us = stub_now_us + 4000000;
    shell(PASS ENTER);
    CHECK("start: after wrong guesses it waits before asking",
          saw("make the next one wait: 4 s") && s_vault == VAULT_OPEN && s_delays >= 20);

    reset();
    s_vault = VAULT_LOCKED;
    s_damaged = true;
    shell("");
    CHECK("start: damaged passphrase data is said, nothing asked",
          saw("is damaged") && !saw("Passphrase:"));

    reset();
    s_battery = (battery_t){.valid = true, .volts = 7.0f, .amps = 0.3f, .percent = 20, .usb = true};
    s_net.state = NET_JOINING;
    s_keyboard = false;
    s_trial = true;
    shell("info" ENTER);
    CHECK("info: on USB, joining, on trial, no keyboard",
          saw("7.00 V, 0.30 A out, 2.1 W, 20 %, on USB") && saw("connecting...") &&
              saw("on trial") && saw("keyboard not attached"));
    reset();
    s_battery =
        (battery_t){.valid = true, .volts = 8.4f, .amps = -0.01f, .percent = 100, .usb = true};
    shell("info" ENTER);
    CHECK("info: full on USB", saw("8.40 V, 0.01 A in, 0.1 W, 100 %, full, on USB"));
    reset();
    s_battery = (battery_t){.valid = true, .volts = 8.4f, .percent = 100, .usb = true};
    shell("info" ENTER);
    CHECK("info: no current, no direction", saw("8.40 V, 0.00 A, 0.0 W, 100 %, full, on USB"));
    reset();
    s_net.state = NET_IDLE;
    shell("info" ENTER);
    CHECK("info: no battery, no Wi-Fi", saw("no battery reading") && saw("not connected"));
    reset();
    shell("info" ENTER);
    CHECK("info: Wi-Fi name, address and signal", saw("home, 192.0.2.10, -60 dBm"));
    CHECK("info: how full the settings are",
          saw("settings " C_0 "412 of 630 entries used\r\n") && !saw("nearly full"));
    s_room_used = 567;
    shell("info" ENTER);
    CHECK("info: settings nearly full",
          saw("567 of 630 entries used, nearly full (see troubleshooting)"));
    s_room = 0;
    shell("info" ENTER);
    CHECK("info: no reading of the settings", saw("settings " C_0 "no reading"));
    CHECK("info: which signatures an update needs",
          saw("updates  " C_0 "need two signatures, Ed25519 and ML-DSA-65\r\n"));
    s_signatures = NULL;
    shell("info" ENTER);
    CHECK("info: built without keys", saw("updates  " C_0 "off (built without signing keys)\r\n"));
    s_signatures = "Ed25519 and ML-DSA-65";
}

static void test_line_editor(void)
{
    reset();
    shell("frobnicate" ENTER);
    CHECK("unknown command", saw("frobnicate: no such command"));
    shell("%n%s%x%n" ENTER);
    CHECK("printf directives typed are only text", saw("%n%s%x%n: no such command"));
    shell("   " ENTER ENTER);
    CHECK("empty lines do nothing", !saw("no such command"));
    shell("  update   a  b " ENTER);
    CHECK("words split at runs of spaces", s_update_argc == 3 && !strcmp(s_update_args[2], "b"));
    shell("update 1 2 3 4 5 6 7 8 9 10" ENTER);
    CHECK("more than 8 words: the rest is dropped",
          s_update_argc == 8 && !strcmp(s_update_args[7], "7"));

    shell("elp" CTRL_A "h" ENTER);
    CHECK("Ctrl+A goes to the start", saw("this list"));
    shell("hlp" LEFT LEFT LEFT RIGHT "e" END ENTER);
    CHECK("Left, Right and End move the cursor", count("this list") == 1);
    shell("helpp" BS ENTER);
    CHECK("Backspace", saw("this list"));
    shell("hhelp" HOME DEL ENTER);
    CHECK("Home and Delete", saw("this list"));
    shell("xxhelp" HOME RIGHT RIGHT CTRL_U ENTER);
    CHECK("Ctrl+U deletes up to the cursor", saw("this list"));
    shell("helpxx" LEFT LEFT CTRL_K CTRL_E ENTER);
    CHECK("Ctrl+K deletes from the cursor, Ctrl+E goes to the end", saw("this list"));
    shell("ping a b   " CTRL_W ENTER);
    CHECK("Ctrl+W deletes a word and the spaces after it", !strcmp(s_pinged, "a"));
    shell(CTRL_W BS DEL LEFT CTRL_U "help" ENTER);
    CHECK("editing keys on an empty line do nothing", saw("this list"));
    shell("help" CTRL_L ENTER);
    CHECK("Ctrl+L clears the screen", saw("\x1b[2J\x1b[H") && saw("this list"));
    shell("help" CTRL_C);
    CHECK("Ctrl+C drops the line", saw("^C") && !saw("this list"));
    shell("help" CTRL_SHIFT "c");
    CHECK("Ctrl+Shift+C too", saw("^C") && !saw("this list"));
    shell(CTRL_D "help" CTRL_D ENTER);
    CHECK("Ctrl+D on an empty line drops it, not on a full one", saw("^C") && saw("this list"));
    shell("he" ALT "x" E_ACUTE ESC "\x1f"
          "lp" ENTER);
    CHECK("Alt+key, Esc, other control keys and non-ASCII are not typed", saw("this list"));

    s_pinged[0] = '\0';
    shell(line("ping %s%s" ENTER, rep('a', 200), rep('b', 100)));
    CHECK("a line has 255 characters at most", strlen(s_pinged) == 250 && s_pinged[249] == 'b');

    // History
    shell("ping one" ENTER "ping two" ENTER "ping two" ENTER UP UP ENTER);
    CHECK("Up brings back earlier lines; a repeated one is kept once", !strcmp(s_pinged, "one"));
    shell(UP UP UP DOWN DOWN DOWN DOWN "help" ENTER);
    CHECK("Down after the newest gives an empty line", saw("this list"));
    for (int i = 0; i < 25; i++)
        shell(line("ping h%d" ENTER, i));
    shell(UP UP UP UP UP UP UP UP UP UP UP UP UP UP UP UP UP UP UP UP UP UP UP ENTER);
    CHECK("history keeps the newest 20", !strcmp(s_pinged, "h5"));

    // Tab
    shell("hel" TAB ENTER);
    CHECK("Tab completes a command", saw("this list"));
    shell("fo" TAB "r" TAB "x" ENTER);
    CHECK("Tab with several matches goes as far as they agree",
          saw("forget-host x") && s_forgets == 1);
    setting_set("hosts", "pc-one", "u@pc1.local");
    setting_set("hosts", "pc-two", "u@pc2.local");
    s_pinged[0] = '\0';
    shell("ping pc" TAB "o" TAB ENTER);
    CHECK("Tab completes a saved host's name", !strcmp(s_pinged, "pc-one"));
    shell("ping zz" TAB ENTER "ping " TAB ENTER "ping pc-" LEFT TAB ENTER);
    CHECK("Tab without a match, after a space or before the end does nothing",
          !strcmp(s_pinged, "pc-"));
    shell(line("update %s pc-o" TAB ENTER, rep('x', 242)));
    CHECK("Tab near the end of a full line stops at its end", !strcmp(s_update_args[2], "pc-on"));
    shell(line("update %s pc-o" TAB "x" ENTER, rep('x', 243)));
    CHECK("Tab on a line with no room left", !strcmp(s_update_args[2], "pc-o"));

    // Redrawing a line longer than the screen is wide
    s_cols = 20;
    shell(line("ping %s" HOME RIGHT ENTER, rep('w', 35)));
    CHECK("a line wider than the screen is redrawn over its rows",
          saw("\x1b[1A") && strlen(s_pinged) == 35);
    s_cols = 20;
    shell(line("ping %s" ENTER, rep('w', 8)));
    CHECK("a prompt and line that fill a row exactly", strlen(s_pinged) == 8);
    s_cols = 100;

    // News about the network's time, at the prompt
    reset();
    s_news = CLOCK_JUMP;
    s_news_then = 1800000000;
    s_news_net = s_news_then + 3 * 86400;
    shell(NOKEY NOKEY "help" ENTER);
    CHECK("time news: the network is days ahead",
          saw("3 days later than this Tab5's clock") && saw("this list"));
    s_news = CLOCK_JUMP;
    s_news_net = INT64_MIN;
    s_news_then = INT64_MAX;
    shell(NOKEY);
    CHECK("time news: times far apart don't overflow",
          saw("292471208677 years earlier than this Tab5's clock"));
    s_news = CLOCK_TOO_EARLY;
    s_news_net = 1700000000;
    shell("he" NOKEY "lp" ENTER);
    CHECK("time news: earlier than this version",
          saw("earlier than this version of the app") && saw("2023") && saw("this list"));
    s_news = CLOCK_TAKE;
    shell(NOKEY "help" ENTER);
    CHECK("time news: none when the time was taken", !saw("network's time"));

    // con_printf() keeps to its buffers
    out_clear();
    s_longest_write = 0;
    con_printf("%s", rep('l', 290));
    for (int i = 0; i < 10; i++)
        con_printf("%s", rep('m', 280));
    char *big = malloc(3001);
    memset(big, '\n', 3000);
    big[3000] = '\0';
    con_printf("%s", big);
    memset(big, 'z', 3000);
    con_printf("%s", big);
    free(big);
    CHECK("con_printf cuts long text off at its buffer",
          s_longest_write <= 2300 && s_longest_write >= 2000);
    CHECK("con_printf turns \\n into \\r\\n", strstr(s_out, "\r\n\r\n"));
}

// Every command with arguments of every shape, too long ones and odd
// characters included: AddressSanitizer stops the test at any byte written or
// read outside a buffer. Questions are off, so each one is answered with no.
static void test_every_command(void)
{
    static const char *const NAMES[] = {
        "ssh",  "claude", "host", "key",   "passphrase", "lock", "usb",  "forget-host",
        "wifi", "vpn",    "auto", "voice", "update",     "ping", "info", "date",
        "tz",   "font",   "flip", "keys",  "clear",      "help"};
    char longest[120], too_long_user[60], too_long_host[80];
    snprintf(longest, sizeof(longest), "%s@%s:65535", rep('u', 32), rep('h', 64));
    snprintf(too_long_user, sizeof(too_long_user), "%s@%s", rep('u', 33), rep('h', 10));
    snprintf(too_long_host, sizeof(too_long_host), "u@%s:22", rep('h', 65));
    const char *shapes[] = {
        "",
        rep('a', 240),
        longest,
        too_long_user,
        too_long_host,
        "a@b@c:1:2",
        "@:",
        "u@pc.local:0",
        "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~",
        "%s%n%s%n",
        "off",
        "after 5 6 7",
        "keys on",
        "add pc u@pc.local",
        "pin pc t k",
        "set 1 2 3 4",
    };
    for (int s = 0; s < (int)(sizeof(shapes) / sizeof(shapes[0])); s++) {
        for (int n = 0; n < (int)(sizeof(NAMES) / sizeof(NAMES[0])); n++) {
            reset();
            setting_set("hosts", "pc", "u@pc.local");
            con_questions(false);
            shell(line("%s %s" ENTER "%s %s %s" ENTER, NAMES[n], shapes[s], NAMES[n], shapes[s],
                       shapes[s]));
        }
    }
    CHECK("every command with long, odd and missing arguments", true);
    reset();
}

static void test_help(void)
{
    static const char *const NAMES[] = {
        "ssh",  "claude", "host", "key",   "passphrase", "lock",    "usb",  "forget-host",
        "wifi", "vpn",    "auto", "voice", "update",     "ping",    "info", "date",
        "tz",   "font",   "flip", "keys",  "clear",      "restart", "help"};
    reset();
    shell("help" ENTER);
    bool all = true;
    for (int i = 0; i < (int)(sizeof(NAMES) / sizeof(NAMES[0])); i++) {
        char want[40];
        snprintf(want, sizeof(want), "  " C_HI "%-12s", NAMES[i]);
        all = all && saw(want);
    }
    CHECK("help lists every command",
          all && saw("open a session on another computer") && saw("this list"));
    shell("keys" ENTER);
    CHECK("keys lists the special keys", saw("Sym + arrows") && saw("Alt + Enter"));
    shell("clear" ENTER);
    CHECK("clear empties the screen and its history", saw("\x1b[2J\x1b[3J\x1b[H"));
    shell("flip" ENTER "flip" ENTER);
    CHECK("flip", s_flips == 2 && !saw("Could not save"));
    shell("font +" ENTER "font -" ENTER);
    CHECK("font + and -", s_font_steps == 0 && !saw("usage") && !saw("Could not save"));
    // Each is used until the next start all the same, but you should know
    s_flash_broken = true;
    shell("flip" ENTER);
    CHECK("flip: flash trouble", s_flips == 3 && saw(NOT_SAVED));
    shell("font +" ENTER);
    CHECK("font: flash trouble", s_font_steps == 1 && saw(NOT_SAVED) && !saw("usage"));
    shell("usb keys off" ENTER);
    CHECK("usb keys off: flash trouble", !s_usb_on && saw(NOT_SAVED));
    shell("tz UTC0" ENTER);
    CHECK("tz: flash trouble", !strcmp(s_tz, "UTC0") && saw(NOT_SAVED) && saw(" UTC"));
    s_flash_broken = false;
    s_usb_on = true;
    s_font_steps = 0;
    s_font_ok = false;
    shell("font +" ENTER);
    s_font_steps = 0;
    CHECK("font at the end of the list", saw("usage: font + | font -") && saw("now medium"));
    s_font_ok = true;
    shell("font" ENTER "font x" ENTER "font + -" ENTER);
    CHECK("font: wrong arguments", count("usage: font") == 3 && s_font_steps == 0);
    shell("restart" ENTER);
    CHECK("restart", saw("Restarting...") && s_delays == 1);
    shell("update from pc" ENTER);
    CHECK("update goes to update.c", s_update_argc == 3 && !strcmp(s_update_args[2], "pc"));
}

static void test_ssh(void)
{
    reset();
    shell("ssh" ENTER);
    CHECK("ssh: no host", saw("usage: ssh") && s_runs == 0);
    shell("ssh u@pc.local" ENTER);
    CHECK("ssh user@host", s_runs == 1 && !strcmp(s_ran.user, "u") &&
                               !strcmp(s_ran.host, "pc.local") && s_ran.port == 22 &&
                               !strcmp(s_ran.label, "u@pc.local") && !strcmp(s_command, "(none)"));
    shell("ssh u@pc.local:2222" ENTER);
    CHECK("ssh user@host:port", s_ran.port == 2222 && !strcmp(s_ran.label, "u@pc.local:2222"));
    shell("ssh pc.local" ENTER "bob" ENTER);
    CHECK("ssh host asks for the user name",
          saw("User name on pc.local: ") && !strcmp(s_ran.user, "bob"));
    shell("ssh pc.local" ENTER CTRL_C);
    CHECK("ssh host: Ctrl+C at the user name", s_runs == 3);
    shell("ssh pc.local" ENTER ENTER);
    CHECK("ssh host: no user name", saw("doesn't look like user@host") && s_runs == 3);
    shell(line("ssh %s" ENTER "%s" ENTER, rep('h', 64), rep('u', 40)));
    CHECK("ssh host: a long user name is cut at the buffer, the question at 40",
          s_runs == 4 && strlen(s_ran.user) == 32 && saw(line("User name on %s: ", rep('h', 40))));
    setting_set("hosts", "pc", "me@pc.local:2200");
    shell("ssh pc" ENTER);
    CHECK("ssh to a saved name: the label shows the name",
          !strcmp(s_ran.host, "pc.local") && s_ran.port == 2200 && !strcmp(s_ran.label, "me@pc"));
    setting_set("hosts", "nouser", "pc.local");
    shell("ssh nouser" ENTER "ann" ENTER);
    CHECK("ssh to a saved name without a user",
          !strcmp(s_ran.user, "ann") && !strcmp(s_ran.label, "ann@nouser"));
    shell("ssh x@pc" ENTER);
    CHECK("ssh with a user to a saved name: the name is a host name", !strcmp(s_ran.host, "pc"));

    const int runs = s_runs;
    shell(line("ssh %s@pc.local" ENTER, rep('u', 33)));
    CHECK("ssh: user name too long", saw("The user name can have 32 characters at most."));
    shell(line("ssh u@%s" ENTER, rep('h', 65)));
    CHECK("ssh: host name too long", saw("The host name can have 64 characters at most."));
    shell(line("ssh %s@%s:65535" ENTER, rep('u', 32), rep('h', 64)));
    CHECK("ssh: the longest names", s_runs == runs + 1 && strlen(s_ran.label) == 103);
    static const char *const BAD[] = {
        "u@pc.local:0", "u@pc.local:65536", "u@pc.local:", "u@pc.local:22x", "u@",
        "u@:22",        "u@pc;reboot",      "u@pc$(x)",    "u@pc/x",         "u@a b"};
    int refused = 0;
    for (int i = 0; i < (int)(sizeof(BAD) / sizeof(BAD[0])); i++) {
        shell(line("ssh %s" ENTER, BAD[i]));
        refused += saw("doesn't look like");
    }
    CHECK("ssh: bad ports and host names are refused", refused == 9 && s_runs == runs + 2);
    shell("ssh @pc.local" ENTER "eve" ENTER);
    CHECK("ssh @host asks for the user name", !strcmp(s_ran.user, "eve"));

    // The network
    reset();
    s_net.state = NET_IDLE;
    shell("ssh u@pc.local" ENTER);
    CHECK("ssh: no Wi-Fi", saw("Waiting for Wi-Fi") && saw("No Wi-Fi.") && s_runs == 0);
    s_net_wait_ok = true;
    shell("ssh u@pc.local" ENTER);
    CHECK("ssh: waits for Wi-Fi", s_runs == 1);
    s_vpn = VPN_WAITING;
    s_vpn_wait_ok = false;
    shell("ssh u@192.0.2.7" ENTER);
    CHECK("ssh: the tunnel doesn't answer",
          saw("Waiting for the VPN") && saw("doesn't answer") && s_runs == 1);
    s_vpn_wait_ok = true;
    shell("ssh u@192.0.2.7" ENTER);
    CHECK("ssh: waits for the tunnel", s_runs == 2);
    shell("ssh u@pc.local" ENTER);
    CHECK("ssh: a host outside the tunnel doesn't wait for it", s_runs == 3);

    // Locked keys: a password may still work, unless the tunnel is needed
    reset();
    s_vault = VAULT_LOCKED;
    s_vpn = VPN_WAITING;
    shell(CTRL_C "ssh u@pc.local" ENTER CTRL_C);
    CHECK("ssh with locked keys: a password may do", s_runs == 1);
    shell(CTRL_C "ssh u@192.0.2.7" ENTER CTRL_C);
    CHECK("ssh with locked keys: no tunnel without its key", s_runs == 1);
    shell(CTRL_C "ssh u@192.0.2.7" ENTER PASS ENTER);
    CHECK("ssh: the passphrase opens the tunnel's key", s_runs == 2 && s_vault == VAULT_OPEN);

    // What update.c uses
    reset();
    ssh_target_t t;
    CHECK("shell_parse_target", shell_parse_target("u@pc.local:23", &t) && t.port == 23);
    con_questions(false);
    CHECK("shell_parse_target without questions", !shell_parse_target("pc.local", &t));
    con_questions(true);
    s_net.state = NET_IDLE;
    CHECK("shell_target needs the network", !shell_target("u@pc.local", &t));
    s_net.state = NET_UP;
    CHECK("shell_target", shell_target("u@pc.local", &t));
}

// One command, typed while the keys are locked: once cancelled, once with the
// passphrase. `then`: what is typed after the passphrase, for a command that
// asks something itself.
static void gate_then(const char *what, const char *command, const char *then, bool (*done)(void),
                      void (*prepare)(void))
{
    char name[160];
    reset();
    if (prepare) prepare();
    s_vault = VAULT_LOCKED;
    shell(line(CTRL_C "%s" ENTER CTRL_C, command));
    snprintf(name, sizeof(name), "%s: locked, Ctrl+C at the passphrase: nothing done", what);
    CHECK(name, !done() && s_vault == VAULT_LOCKED);

    reset();
    if (prepare) prepare();
    s_vault = VAULT_LOCKED;
    shell(line(CTRL_C "%s" ENTER "wrong" ENTER PASS ENTER "%s", command, then));
    snprintf(name, sizeof(name), "%s: locked, with the passphrase: done", what);
    CHECK(name, done() && saw("That is not it."));

    reset();
    if (prepare) prepare();
    s_vault = VAULT_LOCKED;
    s_damaged = true;
    shell(line("%s" ENTER, command));
    snprintf(name, sizeof(name), "%s: damaged passphrase data: nothing done", what);
    CHECK(name, !done() && saw("is damaged") && !saw("Passphrase:"));

    reset();
    if (prepare) prepare();
    shell(line("%s" ENTER "%s", command, then));
    snprintf(name, sizeof(name), "%s: no passphrase: done, nothing asked", what);
    CHECK(name, done() && !saw("Passphrase:"));
}
static void gate(const char *what, const char *command, bool (*done)(void), void (*prepare)(void))
{
    gate_then(what, command, "", done, prepare);
}

static void save_pc(void)
{
    setting_set("hosts", "pc", "u@pc.local");
}
static void usb_off(void)
{
    s_usb_on = false;
}
static void autosave(void)
{
    save_pc();
    setting_set(MY_SETTINGS, "auto", "pc");
}
static bool claude_saved(void)
{
    return get(MY_SETTINGS, "claude") != NULL;
}
static bool host_saved(void)
{
    return get("hosts", "new") != NULL;
}
static bool host_gone(void)
{
    return get("hosts", "pc") == NULL;
}
static bool pinned(void)
{
    return s_pin[0][0] != '\0';
}
static bool unpinned(void)
{
    return s_unpinned[0] != '\0';
}
static bool forgot(void)
{
    return s_forgets == 1;
}
static bool auto_on(void)
{
    return get(MY_SETTINGS, "auto") != NULL;
}
static bool auto_off(void)
{
    return get(MY_SETTINGS, "auto") == NULL;
}
static bool voice_on(void)
{
    return get(MY_SETTINGS, "voice") != NULL;
}
static bool voice_off(void)
{
    return get(MY_SETTINGS, "voice") == NULL;
}
static void voicesave(void)
{
    save_pc();
    setting_set(MY_SETTINGS, "voice", "pc");
}
static bool lock_set(void)
{
    return get(MY_SETTINGS, "lock_after") != NULL;
}
static bool key_shown(void)
{
    return s_shown_keys == 1;
}
static bool tunnel_set(void)
{
    return s_vpn_sets == 1;
}
static bool psk_set(void)
{
    return s_psk_sets == 1;
}
static bool usb_is_on(void)
{
    return s_usb_on;
}

// Is this text anywhere in the program's zeroed static memory (.bss), where
// shell.c keeps the line being typed, the history and Tab's copies? Not
// through AddressSanitizer: the space between two variables is out of bounds
// for it, but harmless to read here.
extern char __bss_start[], _end[];
__attribute__((no_sanitize("address"))) static bool in_memory(const char *text)
{
    const size_t n = strlen(text);
    for (const volatile char *p = __bss_start; p + n <= (const volatile char *)_end; p++) {
        size_t i = 0;
        while (i < n && p[i] == text[i])
            i++;
        if (i == n) return true;
    }
    return false;
}

// What this test file itself kept of a key: the console's output, and what
// the fake vpn_set_psk() was given.
static void forget_own_copies(void)
{
    memset(s_out, 0, sizeof(s_out));
    s_out_len = 0;
    memset(s_psk_given, 0, sizeof(s_psk_given));
}

// `vpn psk`: vpn.c checks the key (test/vpn_unit.c); here, that the command
// asks for it without showing it and leaves no copy behind, refuses it typed
// after the command, and that `vpn` says whether there is one, never what it is.
static void test_vpn_psk(void)
{
    reset();
    shell("vpn" ENTER);
    CHECK("vpn psk: none, no tunnel: nothing said", !saw("preshared"));
    s_vpn_psk = SECRET_OK;
    shell("vpn" ENTER);
    CHECK("vpn psk: one, no tunnel yet: said", saw("With a preshared key."));
    CHECK("vpn psk: versions that know none are named",
          saw("Versions before " VPN_PSK_SINCE " (0.2.0 among them) know none") &&
              saw("vpn psk off"));
    s_vpn_psk = SECRET_NONE;
    setting_set("vpn", "endpoint", "hub.example:51820");
    setting_set("vpn", "addr", "192.0.2.5");
    setting_set("vpn", "net", "192.0.2.0/24");
    shell("vpn" ENTER);
    CHECK("vpn psk: none", saw("No preshared key: vpn psk") && !saw("Versions before"));

    // Asked for, and never shown
    s_vpn = VPN_WAITING;
    int scrubs = s_scrubs;
    shell("vpn psk" ENTER "SECRET-PSK=" ENTER);
    CHECK("vpn psk: asks, and passes on what is typed",
          s_psk_sets == 1 && !strcmp(s_psk_given, "SECRET-PSK=") && saw("Preshared key"));
    CHECK("vpn psk: what is typed is not shown, the key queues are scrubbed",
          !saw("SECRET-PSK") && s_scrubs > scrubs && saw("Connecting..."));
    CHECK("in_memory() finds a key that is there (the fake's copy)", in_memory("SECRET-PSK="));
    forget_own_copies();
    CHECK("vpn psk: no copy left in the console's memory", !in_memory("SECRET-PSK="));
    shell(UP);
    CHECK("vpn psk: Up brings back the command, not the key", saw("vpn psk") && !saw("SECRET"));
    shell("vpn psk" ENTER CTRL_C "vpn psk" ENTER ENTER);
    CHECK("vpn psk: Ctrl+C or nothing typed: nothing changes",
          count("Nothing has changed.") == 2 && s_psk_sets == 1 && !saw("Connecting..."));
    s_vpn_psk = SECRET_OK;
    shell("vpn" ENTER);
    CHECK("vpn psk: there is one",
          saw("With a preshared key.") && !saw("No preshared key") && !saw("SECRET-PSK"));
    shell("vpn psk off" ENTER);
    CHECK("vpn psk off", s_psk_sets == 2 && !strcmp(s_psk_given, "(off)") && saw("Connecting...") &&
                             !saw("Preshared key"));
    s_vpn_psk = SECRET_BAD;
    shell("vpn" ENTER);
    CHECK("vpn psk: damaged",
          saw("The preshared key is damaged.") && !saw("With a preshared key."));

    // Typed after the command: refused, and taken off the screen, out of the
    // history and out of memory
    shell("vpn psk ARG-SECRET-PSK=" ENTER);
    const char *cleared = strstr(s_out, "\x1b[2J\x1b[3J\x1b[H");
    CHECK("vpn psk KEY: refused, the screen and its history cleared",
          s_psk_sets == 2 && cleared && !strstr(cleared, "ARG-SECRET") && saw("Not like that:") &&
              saw("Type " C_HI "vpn psk" C_0 " alone"));
    shell(UP);
    CHECK("vpn psk KEY: not in the history", !saw("ARG-SECRET") && saw("vpn"));
    forget_own_copies();
    CHECK("vpn psk KEY: no copy left in the console's memory", !in_memory("ARG-SECRET-PSK="));
    shell("vpn psk a b" ENTER "vpn psk off b" ENTER);
    CHECK("vpn psk: more words",
          count("Not like that:") == 1 && count("usage: vpn psk") == 1 && s_psk_sets == 2);
    shell(UP UP);
    CHECK("vpn psk: more words, not in the history either", !saw("vpn psk a b"));
    s_vault = VAULT_LOCKED;
    shell(CTRL_C);
    const int asked_at_start = count("Passphrase:");
    shell(CTRL_C "vpn psk ARG-SECRET-PSK=" ENTER);
    CHECK("vpn psk KEY: refused before the passphrase is asked",
          count("Passphrase:") == asked_at_start && saw("Not like that:"));

    // vpn.c refuses it
    reset();
    s_vpn = VPN_WAITING;
    s_vpn_set_ok = false;
    shell("vpn psk" ENTER "not-a-key" ENTER);
    CHECK("vpn psk: refused by vpn.c", s_psk_sets == 1 && saw("That isn't right.") &&
                                           saw("wg genpsk") && saw("Nothing has changed.") &&
                                           !saw("Connecting..."));

    // No tunnel set up: nothing to wait for
    reset();
    shell("vpn psk" ENTER "SECRET-PSK=" ENTER);
    CHECK("vpn psk: no tunnel, no waiting", s_psk_sets == 1 && !saw("Connecting..."));
}

static void test_gates(void)
{
    gate("claude user@host", "claude u@pc.local", claude_saved, NULL);
    gate("host add", "host add new u@pc.local", host_saved, NULL);
    gate("host rm", "host rm pc", host_gone, save_pc);
    gate("host pin", "host pin pc ssh-ed25519 AAAA", pinned, save_pc);
    gate("host unpin", "host unpin pc", unpinned, save_pc);
    gate("forget-host", "forget-host pc.local", forgot, NULL);
    gate("auto NAME", "auto pc", auto_on, save_pc);
    gate("auto off", "auto off", auto_off, autosave);
    gate("voice NAME", "voice pc", voice_on, save_pc);
    gate("voice off", "voice off", voice_off, voicesave);
    gate("lock after", "lock after 5", lock_set, NULL);
    gate("lock after off", "lock after off", lock_set, NULL);
    gate("key", "key", key_shown, NULL);
    gate("vpn set", "vpn set 192.0.2.5 KEY hub.example:51820 192.0.2.0/24", tunnel_set, NULL);
    gate_then("vpn psk", "vpn psk", "KEY" ENTER, psk_set, NULL);
    gate("vpn psk off", "vpn psk off", psk_set, NULL);
    gate("usb keys on", "usb keys on", usb_is_on, usb_off);

    // While unlocked, nothing is asked, except where the passphrase itself is
    // the point: changing it, and USB typing back on.
    reset();
    s_vault = VAULT_OPEN;
    shell("host add new u@pc.local" ENTER "auto new" ENTER "lock after 3" ENTER
          "claude u@pc.local" ENTER);
    CHECK("unlocked: no questions",
          !saw("Passphrase:") && host_saved() && auto_on() && claude_saved());
    reset();
    s_vault = VAULT_OPEN;
    s_usb_on = false;
    shell("usb keys on" ENTER CTRL_C);
    CHECK("usb keys on: asks for the passphrase also while unlocked",
          saw("The passphrase you have now: ") && !s_usb_on && saw("Nothing has changed."));
    shell("usb keys on" ENTER "wrong" ENTER PASS ENTER);
    CHECK("usb keys on: with the passphrase", s_usb_on && saw("Ctrl+C leaves it as it is"));

    reset();
    s_vault = VAULT_LOCKED;
    CHECK("shell_unlock: locked, no answer", !unlock_with(CTRL_C));
    CHECK("shell_unlock: with the passphrase", unlock_with(PASS ENTER) && s_vault == VAULT_OPEN);
    con_questions(false);
    s_vault = VAULT_LOCKED;
    CHECK("shell_unlock: no questions, no unlock", !shell_unlock());
    con_questions(true);
}

static void test_host(void)
{
    reset();
    setting_set("hosts", "pc", "u@pc.local");
    setting_set("sshpins", "p1", "ssh-ed25519 SHA256:abc pc.local:22");
    setting_set("sshpins", "p2", "broken");
    setting_set("hosts", "long", rep('x', 160));
    shell("host" ENTER);
    CHECK("host lists saved hosts and pins",
          saw("pc") && saw("u@pc.local") && saw("pc.local:22  ssh-ed25519 SHA256:abc") &&
              !saw("broken") && !saw(rep('x', 160)) && saw("host add NAME") && saw("host known") &&
              s_known_lists == 0);
    // Whoever had the Tab5 could have put escape codes into the flash: shown, not done
    setting_set("hosts", "evil\x1b[2J", "u@\x1b]0;owned\x07pc.local");
    setting_set("sshpins", "p3", "ssh-ed25519\x1b[31m SHA256:\x1b[2Jx \x1b[1mpc.local:22");
    shell("host" ENTER);
    CHECK("host: escape codes in saved values are shown harmlessly",
          saw("evil?[2J") && saw("u@?]0;owned?pc.local") &&
              saw("?[1mpc.local:22  ssh-ed25519?[31m SHA256:?[2Jx") && !saw("\x1b[2J") &&
              !saw("\x1b]0;") && !saw("\x07") && !saw("\x1b[31m") && !saw("\x1b[1m"));
    setting_set("hosts", "evil\x1b[2J", NULL);
    setting_set("sshpins", "p3", NULL);
    shell("host add" ENTER "host add pc" ENTER "host pin pc t" ENTER "host unpin" ENTER
          "host frob a b" ENTER "host known x" ENTER);
    CHECK("host: wrong arguments show the list",
          count("Saved hosts:") == 6 && !pinned() && !unpinned() && s_known_lists == 0);
    // Shown like `host` itself, without the passphrase: it changes nothing
    s_vault = VAULT_LOCKED;
    shell(CTRL_C "host known" ENTER); // Ctrl+C: the question at the start
    CHECK("host known: lists the known keys, locked too",
          s_known_lists == 1 && saw("(the known keys)") && !saw("Saved hosts:") && saw("^C") &&
              !then_saw("^C", "Passphrase:") && s_vault == VAULT_LOCKED);
    s_vault = VAULT_OFF;

    shell("host add new u@pc.local:2222" ENTER);
    CHECK("host add",
          saw("Saved. Connect with: ssh new") && !strcmp(get("hosts", "new"), "u@pc.local:2222"));
    shell(line("host add %s u@pc.local" ENTER, rep('n', 15)));
    CHECK("host add: a name of 15 characters", get("hosts", rep('n', 15)));
    shell(line("host add %s u@pc.local" ENTER, rep('n', 16)));
    CHECK("host add: 16 are too many", saw("The name can have 15 characters at most."));
    shell(line("host add x %s@pc.local" ENTER, rep('u', 33)));
    CHECK("host add: user name too long", saw("The user name can have 32") && !get("hosts", "x"));
    shell(line("host add x u@%s" ENTER, rep('h', 65)));
    CHECK("host add: host name too long", saw("The host name can have 64") && !get("hosts", "x"));
    shell(line("host add x %s@%s:65535" ENTER, rep('u', 32), rep('h', 64)));
    CHECK("host add: the longest that is right",
          get("hosts", "x") && strlen(get("hosts", "x")) == 103);
    shell(line("host add y u@pc.local:%s22" ENTER, rep('0', 100)));
    CHECK("host add: longer than can be read back", saw("That is too long.") && !get("hosts", "y"));
    // What ssh would refuse is not saved either
    shell("host add b1 u@pc.local:0" ENTER "host add b2 u@pc.local:99999" ENTER
          "host add b3 u@pc;reboot" ENTER "host add b4 u@" ENTER "host add b5 u@pc.local:x" ENTER);
    CHECK("host add: a bad port or host is refused",
          count("That doesn't look like user@host or user@host:port") == 5 && !get("hosts", "b1") &&
              !get("hosts", "b2") && !get("hosts", "b3") && !get("hosts", "b4") &&
              !get("hosts", "b5"));
    shell("host add a@b u@pc.local" ENTER);
    CHECK("host add: a name with @ is refused",
          saw("The name can't have an @ in it.") && !get("hosts", "a@b"));
    shell("host add nouser pc.local" ENTER);
    CHECK("host add: the user may come later", get("hosts", "nouser"));
    s_flash_broken = true;
    shell("host add z u@pc.local" ENTER);
    CHECK("host add: flash trouble", saw(NOT_SAVED) && !get("hosts", "z"));
    shell("host rm new" ENTER);
    CHECK("host rm: flash trouble", saw(NOT_SAVED));
    s_flash_broken = false;
    shell("host rm new" ENTER "host rm nothing" ENTER);
    CHECK("host rm", !get("hosts", "new") && !saw("Could not save"));

    shell("host pin pc ssh-ed25519 AAAAkey" ENTER);
    CHECK("host pin a saved name", !strcmp(s_pin[0], "pc.local") && !strcmp(s_pin[1], "22") &&
                                       !strcmp(s_pin[2], "ssh-ed25519") &&
                                       !strcmp(s_pin[3], "AAAAkey"));
    shell("host pin pc.local:2222 ecdsa SHA256:xyz" ENTER);
    CHECK("host pin host:port", !strcmp(s_pin[0], "pc.local") && !strcmp(s_pin[1], "2222"));
    shell("host pin x@other.local t k" ENTER);
    CHECK("host pin user@host: the user doesn't matter", !strcmp(s_pin[0], "other.local"));
    s_pin[0][0] = '\0';
    shell("host pin pc;x t k" ENTER "host pin pc.local:0 t k" ENTER);
    CHECK("host pin: a bad name or port", !pinned() && count("doesn't look like") == 2);
    shell(line("host pin %s@%s:2222 t k" ENTER, rep('u', 32), rep('h', 64)));
    CHECK("host pin: the longest user@host:port keeps its port", !strcmp(s_pin[1], "2222"));
    s_forgot[0] = '\0';
    shell(line("forget-host %s@%s:2222" ENTER, rep('u', 32), rep('h', 64)));
    CHECK("forget-host: the longest user@host:port keeps its port", strstr(s_forgot, ":2222"));
    shell("host unpin pc" ENTER);
    CHECK("host unpin, not pinned", saw("pc.local port 22 wasn't pinned."));
    s_unpin_gives = SSH_REMOVED;
    shell("host unpin pc.local:2200" ENTER);
    CHECK("host unpin", saw("pc.local port 2200 is no longer pinned."));
    s_unpin_gives = SSH_OTHERS_IN_SLOT;
    shell("host unpin pc.local:2200" ENTER);
    CHECK("host unpin, another server's pin in its place: said once, nothing else",
          count("Not changed:") == 1 && !saw("wasn't pinned") && !saw("no longer pinned"));
    s_unpin_gives = SSH_REMOVE_FAILED;
    shell("host unpin pc.local:2200" ENTER);
    CHECK("host unpin, the settings can't be written", saw(NOT_SAVED) && !saw("pinned."));

    shell("forget-host" ENTER);
    CHECK("forget-host: no host", saw("usage: forget-host"));
    shell("forget-host pc" ENTER);
    CHECK("forget-host a saved name",
          !strcmp(s_forgot, "pc.local:22") && saw("Forgot the saved key of pc.local port 22."));
    s_pinned = true;
    shell("forget-host pc.local:2200" ENTER);
    CHECK("forget-host: a pinned key stays",
          !strcmp(s_forgot, "pc.local:2200") && saw("Its pinned key stays"));
    s_pinned = false;
    s_forget_gives = SSH_OTHERS_IN_SLOT;
    shell("forget-host pc" ENTER);
    CHECK("forget-host, another server's key in its place: said once, nothing else",
          count("Not changed:") == 1 && !saw("Forgot"));
    s_forget_gives = SSH_NONE_SAVED;
    shell("forget-host pc" ENTER);
    CHECK("forget-host, nothing saved",
          saw("No key of pc.local port 22 was saved.") && !saw("Forgot"));
    s_forget_gives = SSH_REMOVE_FAILED;
    shell("forget-host pc" ENTER);
    CHECK("forget-host, the settings can't be written", saw(NOT_SAVED) && !saw("Forgot"));
    s_forgets = 0;
    shell("forget-host a|b" ENTER);
    CHECK("forget-host: a bad name", s_forgets == 0 && saw("doesn't look like"));
}

static void test_claude(void)
{
    reset();
    shell("claude" ENTER);
    CHECK("claude: not set up yet", saw("Runs Claude Code on another computer") && s_runs == 0);
    shell("claude u@pc.local" ENTER);
    CHECK("claude user@host",
          s_runs == 1 && !strcmp(s_ran.host, "pc.local") && strstr(s_command, "'cd ~ || exit;") &&
              strstr(s_command, "new-session -A -s claude") && !get(MY_SETTINGS, "claude_dir"));
    shell("claude u@pc.local src/my-project_2.0" ENTER);
    CHECK("claude user@host folder",
          strstr(s_command, "'cd src/my-project_2.0 || exit;") &&
              !strcmp(get(MY_SETTINGS, "claude_dir"), "src/my-project_2.0"));
    shell("claude" ENTER);
    CHECK("claude again: where it was",
          s_runs == 3 && strstr(s_command, "cd src/my-project_2.0 ||"));
    shell(line("claude u@pc.local ~/%s" ENTER, rep('d', 97)));
    CHECK("claude: the longest folder", s_runs == 4 && strstr(s_command, rep('d', 97)));

    static const char *const BAD[] = {"a;b", "$(reboot)", "`x`", "a'b", "a\"b",
                                      "a|b", "a&b",       "x>y", "*",   "a\\b"};
    int refused = 0;
    for (int i = 0; i < (int)(sizeof(BAD) / sizeof(BAD[0])); i++) {
        shell(line("claude u@pc.local %s" ENTER, BAD[i]));
        refused += saw("Folder names may only have");
    }
    CHECK("claude: a folder that could do more than name a folder is refused",
          refused == 10 && s_runs == 4);
    shell("claude u@pc;x" ENTER);
    CHECK("claude: a bad host", saw("doesn't look like") && s_runs == 4);
    s_flash_broken = true;
    shell("claude u@other.local" ENTER);
    CHECK("claude: flash trouble", saw(NOT_SAVED) && s_runs == 4);
    s_flash_broken = false;
    s_net.state = NET_IDLE;
    shell("claude u@pc.local" ENTER);
    CHECK("claude: no Wi-Fi", saw("No Wi-Fi.") && s_runs == 4);
    s_net.state = NET_UP;

    // What is saved must be read back as it was: cut off, it would be another place
    shell(line("claude u@pc.local %s" ENTER, rep('d', 120)));
    CHECK("claude: a folder too long to keep is refused", saw("too long") && s_runs == 4);
    shell(line("claude %s@%s" ENTER, rep('u', 30), rep('h', 90)));
    CHECK("claude: user@host too long to keep is refused",
          saw("too long") && s_runs == 4 && !strstr(get(MY_SETTINGS, "claude"), "hhhh"));
}

// Who hears the microphone: a saved host with a user, behind the passphrase
// (the gates above); never connects by itself.
static void test_voice(void)
{
    reset();
    shell("voice" ENTER);
    CHECK("voice: nobody", saw("No host hears you.") && saw("voice NAME"));
    shell("voice nothere" ENTER);
    CHECK("voice: an unknown name",
          saw("First save it, with its user name: host add nothere") && !voice_on());
    setting_set("hosts", "nouser", "pc.local");
    shell("voice nouser" ENTER);
    CHECK("voice: a saved host without a user", saw("First save it") && !voice_on());
    shell(line("voice %s" ENTER, rep('n', 40)));
    CHECK("voice: a long name", saw(line("host add %s user@address", rep('n', 15))) && !voice_on());
    shell("voice a b" ENTER);
    CHECK("voice: usage", saw("usage: voice") && !voice_on());
    save_pc();
    shell("voice pc" ENTER);
    CHECK("voice NAME: set, and says how",
          voice_on() && !strcmp(get(MY_SETTINGS, "voice"), "pc") &&
              saw("In sessions to " C_HI "pc" C_0 ", hold Ctrl+Space") && s_runs == 0);
    s_flash_broken = true;
    shell("voice off" ENTER);
    CHECK("voice off: flash trouble", saw(NOT_SAVED) && voice_on());
    s_flash_broken = false;
    shell("voice off" ENTER);
    CHECK("voice off", saw("No host hears you.") && !voice_on());
}

static void test_auto(void)
{
    reset();
    shell("auto" ENTER);
    CHECK("auto: off", saw("Doesn't connect by itself."));
    shell("auto nothere" ENTER);
    CHECK("auto: an unknown name",
          saw("First save it, with its user name: host add nothere") && !auto_on());
    setting_set("hosts", "nouser", "pc.local");
    shell("auto nouser" ENTER);
    CHECK("auto: a saved host without a user", saw("First save it") && !auto_on());
    shell(line("auto %s" ENTER, rep('n', 40)));
    CHECK("auto: a long name", saw(line("host add %s user@address", rep('n', 15))) && !auto_on());

    save_pc();
    shell("auto pc" ENTER);
    CHECK("auto NAME connects at once", saw("Connects to") && saw("Connecting to pc by itself") &&
                                            s_runs == 1 && !strcmp(s_ran.label, "u@pc"));
    CHECK("auto: says the session ended, and how to start again",
          saw("Stopped connecting by itself") && saw("the session ended without an error") &&
              saw("starts it again"));
    shell("auto" ENTER); // the start connects, from now on
    CHECK("auto: shows the host, doesn't connect again", saw("Connects to") && s_runs == 2);
    s_flash_broken = true;
    shell("auto off" ENTER);
    CHECK("auto off: flash trouble", saw(NOT_SAVED) && !saw("Doesn't connect") && auto_on());
    s_flash_broken = false;
    shell("auto off" ENTER);
    CHECK("auto off", saw("Doesn't connect by itself.") && !auto_on());
    const int runs = s_runs;
    s_flash_broken = true;
    shell("auto pc" ENTER);
    CHECK("auto NAME: flash trouble, so no session",
          saw(NOT_SAVED) && !auto_on() && s_runs == runs);
    s_flash_broken = false;

    // At the start
    reset();
    autosave();
    shell("");
    CHECK("start: connects by itself", s_runs == 1 && s_update_checks >= 2);
    reset();
    autosave();
    s_vault = VAULT_LOCKED;
    shell(CTRL_C);
    CHECK("start: locked keys, no passphrase: doesn't connect", s_runs == 0);
    reset();
    autosave();
    s_vault = VAULT_LOCKED;
    shell(PASS ENTER);
    CHECK("start: with the passphrase it connects", s_runs == 1);
    reset();
    setting_set(MY_SETTINGS, "auto", "gone");
    shell("");
    CHECK("start: the saved host was removed", s_runs == 0);
    reset();
    setting_set(MY_SETTINGS, "auto", "pc");
    setting_set("hosts", "pc", "u@pc;x");
    shell("");
    CHECK("start: a saved host that isn't right", s_runs == 0 && saw("doesn't look like"));

    // Again and again, waiting longer between tries, until a key
    reset();
    autosave();
    s_results[0] = s_results[1] = s_results[2] = s_results[3] = s_results[4] = SSH_LOST;
    s_results[5] = SSH_UNREACHABLE;
    s_results[6] = SSH_FAILED;
    shell(NOKEY NOKEY NOKEY NOKEY NOKEY NOKEY NOKEY);
    CHECK("auto: tries again after a drop, waiting longer each time, at most 30 s",
          s_runs == 8 && s_waits[0] == 2000 && s_waits[1] == 4000 && s_waits[2] == 8000 &&
              s_waits[3] == 16000 && s_waits[4] == 30000 && s_waits[5] == 30000 &&
              s_waits[6] == 30000);
    reset();
    autosave();
    s_results[0] = SSH_LOST;
    shell("x");
    CHECK("auto: a key while it waits stops it", s_runs == 1 && saw("a key was pressed"));
    reset();
    autosave();
    s_results[0] = SSH_REFUSED;
    shell("");
    CHECK("auto: refused, no more tries",
          s_runs == 1 && s_nwaits == 1 && s_waits[0] == 1000 && saw("the server refused"));
    reset();
    autosave();
    s_results[0] = SSH_SIGNATURE_REFUSED;
    shell("");
    CHECK("auto: signature refused, no more tries", s_runs == 1);
    reset();
    autosave();
    s_results[0] = s_results[1] = SSH_LOST;
    s_session_us = 61000000;
    shell(NOKEY NOKEY);
    CHECK("auto: after a long session it tries again soon",
          s_runs == 3 && s_waits[0] == 2000 && s_waits[1] == 2000);

    // Waiting for the network
    reset();
    autosave();
    s_net.state = NET_IDLE;
    s_quiet_ms = 41000;
    shell("");
    CHECK("auto: no known network after 40 s: the Wi-Fi screen",
          s_wifi_screens == 1 && s_runs == 0 && saw("no Wi-Fi it knows"));
    reset();
    autosave();
    s_net.state = NET_IDLE;
    s_wifi_gives = NET_UP;
    s_quiet_ms = 41000;
    shell("");
    CHECK("auto: a network chosen there: connects", s_wifi_screens == 1 && s_runs == 1);
    reset();
    autosave();
    s_net.state = NET_FAILED;
    s_quiet_ms = 200;
    shell("");
    CHECK("auto: the Wi-Fi chip failed", s_runs == 0 && saw("the Wi-Fi chip did not start"));
    reset();
    autosave();
    s_net.state = NET_JOINING;
    shell("q");
    CHECK("auto: a key while it waits for the network", s_runs == 0 && s_waits[0] == 200);
    reset();
    setting_set("hosts", "pc", "u@192.0.2.7");
    setting_set(MY_SETTINGS, "auto", "pc");
    s_vpn = VPN_WAITING;
    shell(NOKEY "x");
    CHECK("auto: waits for the tunnel", s_runs == 0 && s_nwaits >= 2);
}

static void test_passphrase(void)
{
    reset();
    shell("passphrase" ENTER);
    CHECK("passphrase: none", saw("No passphrase: whoever has this Tab5 can read its keys."));
    shell("passphrase set" ENTER "tiny" ENTER PASS ENTER
          "different!!!" ENTER PASS ENTER PASS ENTER);
    CHECK("passphrase set: too short, then different, then right",
          saw("It needs 8 characters at least") && saw("Those were different") && s_protects == 1 &&
              !strcmp(s_protected, PASS) && saw("Done.") && s_vault == VAULT_OPEN);
    CHECK("passphrase set: never shown", !saw(PASS) && !saw("tiny") && !saw("different!!!"));
    shell("passphrase" ENTER);
    CHECK("passphrase: protected and unlocked",
          saw("are protected, and unlocked until") && saw("15 minutes"));

    // Changing it takes the old one, also while unlocked
    shell("passphrase set" ENTER CTRL_C);
    CHECK("passphrase set: Ctrl+C at the old one",
          saw("The passphrase you have now: ") && s_protects == 1 && saw("Nothing has changed."));
    shell("passphrase set" ENTER ENTER "wrong" ENTER PASS ENTER "nine char" ENTER
          "nine char" ENTER);
    CHECK("passphrase set: with the old one; a short new one is set with a warning",
          saw("That is not it.") && saw("That is short.") && !strcmp(s_protected, "nine char"));
    s_vault = VAULT_OPEN;
    shell("passphrase set" ENTER PASS ENTER "a new passphrase" ENTER CTRL_C);
    CHECK("passphrase set: Ctrl+C at the second", s_protects == 2 && saw("Nothing has changed."));
    shell("passphrase set" ENTER PASS ENTER CTRL_C);
    CHECK("passphrase set: Ctrl+C at the first", s_protects == 2);
    s_protect_ok = false;
    shell("passphrase set" ENTER PASS ENTER "a new passphrase" ENTER "a new passphrase" ENTER);
    CHECK("passphrase set: failed", saw("That did not work.") && s_protects == 3);
    s_protect_ok = true;
    shell(line("passphrase set" ENTER PASS ENTER "%s" ENTER "%s" ENTER, rep('p', 140),
               rep('p', 140)));
    CHECK("passphrase set: 128 characters at most", strlen(s_protected) == 128);

    // Off
    reset();
    s_vault = VAULT_OPEN;
    shell("passphrase off" ENTER CTRL_C);
    CHECK("passphrase off: Ctrl+C", s_offs == 0 && s_vault == VAULT_OPEN);
    shell("passphrase off" ENTER PASS ENTER);
    CHECK("passphrase off", s_offs == 1 && s_vault == VAULT_OFF && saw("No passphrase: whoever"));
    shell("passphrase off" ENTER);
    CHECK("passphrase off: there is none", s_offs == 1 && !saw("you have now"));
    reset();
    s_vault = VAULT_LOCKED;
    shell(CTRL_C "passphrase off" ENTER CTRL_C);
    CHECK("passphrase off, locked: Ctrl+C asks nothing more",
          s_offs == 0 && then_saw("Nothing has changed.", "tab5") &&
              !then_saw("Nothing has changed.", "Passphrase: "));
    reset();
    s_vault = VAULT_LOCKED;
    s_damaged = true;
    shell("passphrase off" ENTER "passphrase set" ENTER);
    CHECK("passphrase off and set, damaged: said once each",
          count("is damaged") == 3 && s_offs == 0 && s_protects == 0);

    // Forget
    reset();
    shell("passphrase forget" ENTER);
    CHECK("passphrase forget: there is none", saw("There is no passphrase."));
    s_vault = VAULT_LOCKED;
    shell(CTRL_C "passphrase forget" ENTER "no" ENTER);
    CHECK("passphrase forget: no", s_forgets_all == 0 && s_vault == VAULT_LOCKED);
    shell(CTRL_C "passphrase forget" ENTER CTRL_C);
    CHECK("passphrase forget: Ctrl+C", s_forgets_all == 0);
    shell(CTRL_C "passphrase forget" ENTER ENTER);
    CHECK("passphrase forget: an empty answer is no", s_forgets_all == 0);
    s_damaged = true;
    setting_set("hosts", "hub", "me@hub");
    setting_set("sshhosts", "0011223344556677", "ssh-ed25519 SHA256:x hub:22");
    setting_set("sshpins", "0011223344556677", "ssh-ed25519 SHA256:x hub:22");
    setting_set(MY_SETTINGS, "auto", "hub");
    setting_set(MY_SETTINGS, "voice", "hub");
    setting_set(MY_SETTINGS, "claude", "me@hub");
    setting_set(MY_SETTINGS, "claude_dir", "src");
    setting_set(MY_SETTINGS, "update", "hub");
    setting_set("vpn", "endpoint", "192.0.2.1:51820");
    setting_set(MY_SETTINGS, "font", "2");
    s_flash_broken = true;
    shell("passphrase forget" ENTER "yes" ENTER);
    s_flash_broken = false;
    CHECK("passphrase forget: the hosts can't be deleted, so the passphrase stays",
          s_forgets_all == 0 && s_vault == VAULT_LOCKED && saw("That did not work."));
    s_vpn_restarts = 0;
    shell("passphrase forget" ENTER "Yes" ENTER);
    CHECK("passphrase forget: the passphrase goes last", s_forgot_last);
    CHECK("passphrase forget: yes, also when damaged", s_forgets_all == 1 && s_vault == VAULT_OFF &&
                                                           s_vpn_restarts == 1 &&
                                                           saw("No passphrase:"));
    CHECK("passphrase forget: hosts, known and pinned keys, auto deleted; the rest stays",
          !get("hosts", "hub") && !get("sshhosts", "0011223344556677") &&
              !get("sshpins", "0011223344556677") && !get(MY_SETTINGS, "auto") &&
              get(MY_SETTINGS, "font") && saw("auto" C_0 ", "));
    CHECK("passphrase forget: who hears the microphone goes too",
          !get(MY_SETTINGS, "voice") && saw("voice" C_0 ", the "));
    CHECK("passphrase forget: claude host and folder, update host deleted; the VPN stays",
          !get(MY_SETTINGS, "claude") && !get(MY_SETTINGS, "claude_dir") &&
              !get(MY_SETTINGS, "update") && get("vpn", "endpoint") &&
              saw("claude" C_0 " host and folder") && saw("update from" C_0 ") go too"));

    reset();
    shell("passphrase x" ENTER "passphrase set now" ENTER);
    CHECK("passphrase: wrong arguments", count("usage: passphrase") == 2);
    reset();
    s_vault = VAULT_LOCKED;
    shell(CTRL_C "passphrase" ENTER PASS ENTER);
    CHECK("passphrase: unlocks", s_vault == VAULT_OPEN && saw("Unlocked."));
}

static void test_lock(void)
{
    reset();
    shell("lock" ENTER);
    CHECK("lock: no passphrase",
          saw("There is no passphrase, so there is nothing to lock with.") && !s_covered);
    s_vault = VAULT_LOCKED;
    s_damaged = true;
    shell("lock" ENTER);
    CHECK("lock: damaged", saw("is damaged") && !s_covered);

    reset();
    s_vault = VAULT_OPEN;
    shell("lock" ENTER "lock" ENTER);
    CHECK("lock: hides the console and locks the keys",
          s_keys_locked && s_covered && strstr(s_covers, "Locked|") && s_vault == VAULT_LOCKED);
    CHECK("lock twice: once", s_locks == 1);
    CHECK("lock: the microphone stops", s_voice_stops == 1);
    lock_task("wrong" ENTER "x" BS CTRL_U "ab" CTRL_C ALT "x" E_ACUTE ESC NOKEY PASS ENTER, 1);
    CHECK("lock screen: a wrong passphrase, then the right one",
          strstr(s_covers, "That is not it.") && strstr(s_covers, "Passphrase: *____") &&
              !s_covered && !s_keys_locked && s_vault == VAULT_OPEN && s_unlocks == 2 &&
              !strcmp(s_tried, PASS));
    CHECK("lock screen: the passphrase is never shown",
          !strstr(s_covers, PASS) && !strstr(s_covers, "wrong"));
    lock_task("", 3);
    CHECK("lock task: unlocked again, it only watches", s_delays == 3);

    // Long passphrases, waiting
    reset();
    s_vault = VAULT_OPEN;
    shell("lock" ENTER);
    s_wait_until_us = stub_now_us + 1000000;
    lock_task(line("%s" ENTER ENTER NOKEY NOKEY NOKEY NOKEY NOKEY BS BS BS ENTER, rep('q', 140)),
              1);
    CHECK("lock screen: 32 stars at most, 128 characters, no tries while it waits",
          strstr(s_covers, line("Passphrase: %s", rep('*', 32))) && strstr(s_covers, "wait: 1 s") &&
              s_unlocks == 1 && strlen(s_tried) == 125);
    lock_task(ENTER PASS ENTER, 1);
    CHECK("lock screen: Enter on nothing does nothing", s_unlocks == 2 && !s_covered);

    // By itself after a pause
    reset();
    s_vault = VAULT_OPEN;
    shell("");
    s_idle_ms = 15 * 60000 + 1;
    lock_task(PASS ENTER, 2);
    CHECK("lock task: locks after 15 minutes without a key",
          strstr(s_covers, "Locked|") && s_locks == 1 && s_vault == VAULT_OPEN);
    s_idle_ms = 15 * 60000;
    s_covers[0] = '\0';
    lock_task("", 5);
    CHECK("lock task: not before", !s_covers[0]);
    s_vault = VAULT_OFF;
    s_idle_ms = 99 * 60000;
    lock_task("", 26);
    CHECK("lock task: nothing to lock with", !s_covers[0] && s_locks == 1);
    reset();
    s_vault = VAULT_LOCKED; // the passphrase was skipped at start
    shell("");
    s_idle_ms = 15 * 60000 + 1;
    lock_task(PASS ENTER, 2);
    CHECK("lock task: also when the keys were never unlocked",
          strstr(s_covers, "Locked|") && s_vault == VAULT_OPEN);

    // lock after
    reset();
    s_vault = VAULT_OPEN;
    shell("lock after 1" ENTER "lock after" ENTER);
    CHECK("lock after 1", count("Locks itself after 1 minute without") == 2 &&
                              !strcmp(get(MY_SETTINGS, "lock_after"), "1"));
    shell("passphrase" ENTER);
    CHECK("passphrase says lock after", saw("or after 1 minute without a key press"));
    shell("lock after 999" ENTER);
    CHECK("lock after 999",
          saw("after 999 minutes") && !strcmp(get(MY_SETTINGS, "lock_after"), "999"));
    shell("lock after off" ENTER "passphrase" ENTER);
    CHECK("lock after off", saw("Doesn't lock itself.") &&
                                !strcmp(get(MY_SETTINGS, "lock_after"), "0") &&
                                saw("unlocked until " C_HI "lock" C_0 " or the next start"));
    s_idle_ms = 1000 * 60000;
    lock_task("", 3);
    CHECK("lock after off: never by itself", !s_covered);
    static const char *const BAD[] = {"0",    "-1", "1000", "5x", "x", "", "99999999999999999999",
                                      "0x10", "+"};
    int refused = 0;
    for (int i = 0; i < (int)(sizeof(BAD) / sizeof(BAD[0])); i++) {
        shell(line("lock after %s" ENTER, BAD[i]));
        refused += saw("usage: lock after MINUTES");
    }
    CHECK("lock after: bad numbers", refused == 8 && !strcmp(get(MY_SETTINGS, "lock_after"), "0"));
    shell("lock now" ENTER "lock after 5 6" ENTER);
    CHECK("lock: wrong arguments", count("usage: lock ") == 2);
    s_flash_broken = true;
    shell("lock after 5" ENTER);
    CHECK("lock after: flash trouble", saw(NOT_SAVED));
    s_flash_broken = false;
    reset();
    shell("lock after 7" ENTER);
    CHECK("lock after without a passphrase: no effect",
          saw("has no effect") && saw("after 7 minutes"));
    setting_set(MY_SETTINGS, "lock_after", "4000");
    shell("lock after" ENTER);
    CHECK("lock after: a stored number out of range is 15", saw("after 15 minutes"));
}

static void test_other_commands(void)
{
    reset();
    shell("usb" ENTER "usb keys" ENTER);
    CHECK("usb: on", count("Typing over USB is ") == 2 && saw("on" C_0));
    shell("usb keys off" ENTER);
    CHECK("usb keys off", !s_usb_on && saw("the cable doesn't"));
    shell("usb keys on" ENTER);
    CHECK("usb keys on, no passphrase", s_usb_on);
    s_vault = VAULT_OPEN;
    shell("usb keys on" ENTER);
    CHECK("usb keys on while on: nothing asked", s_usb_on && !saw("you have now"));
    shell("usb x" ENTER "usb keys maybe" ENTER "usb keys on now" ENTER);
    CHECK("usb: wrong arguments", count("usage: usb keys") == 3);

    reset();
    shell("key new" ENTER "yes" ENTER "key new" ENTER "Y" ENTER);
    CHECK("key new: yes", s_new_keys == 2);
    shell("key new" ENTER "no" ENTER "key new" ENTER CTRL_C "key new" ENTER ENTER);
    CHECK("key new: anything but yes", s_new_keys == 2 && s_shown_keys == 0);
    con_questions(false);
    shell("key new" ENTER);
    CHECK("key new: no questions, no new key", s_new_keys == 2);
    con_questions(true);
    reset();
    s_vault = VAULT_LOCKED;
    shell(CTRL_C "key new" ENTER CTRL_C);
    CHECK("key new: locked", s_new_keys == 0 && !saw("Replace this Tab5's key?"));
    shell(CTRL_C "key new" ENTER PASS ENTER "yes" ENTER);
    CHECK("key new: with the passphrase", s_new_keys == 1);

    reset();
    shell("vpn" ENTER);
    CHECK("vpn: no tunnel yet", saw("OUR-PUBLIC-KEY") && saw("No tunnel yet"));
    shell("vpn set 192.0.2.5 KEY= hub.example:51820 192.0.2.0/24" ENTER);
    CHECK("vpn set", s_vpn_sets == 1 && !strcmp(s_vpn_args[0], "192.0.2.5") &&
                         !strcmp(s_vpn_args[1], "KEY=") &&
                         !strcmp(s_vpn_args[2], "hub.example:51820") &&
                         !strcmp(s_vpn_args[3], "192.0.2.0/24") && saw("Connecting..."));
    s_vpn_valid = false;
    shell("vpn set 192.0.2.5 KEY= hub.example:51820 198.51.100.0/24" ENTER);
    CHECK("vpn set: refused by vpn.c", saw("That isn't right.") && s_vpn_sets == 1);
    s_vpn_valid = true;
    s_vpn_set_ok = false;
    shell("vpn set 192.0.2.5 KEY= hub.example:51820 192.0.2.0/24" ENTER);
    CHECK("vpn set: right, but not saved",
          saw(NOT_SAVED) && !saw("That isn't right.") && !saw("Connecting...") && s_vpn_sets == 2);
    s_vpn_set_ok = true;
    shell("vpn set 192.0.2.5 KEY= hub.example:51820" ENTER "vpn set a b c d e" ENTER
          "vpn set" ENTER);
    CHECK("vpn set: wrong number of arguments", count("That isn't right.") == 3 && s_vpn_sets == 2);
    setting_set("vpn", "endpoint", "hub.example:51820");
    setting_set("vpn", "addr", "192.0.2.5");
    setting_set("vpn", "net", "192.0.2.0/24");
    s_vpn = VPN_UP;
    shell("vpn" ENTER);
    CHECK("vpn: up",
          saw("Tunnel to hub.example:51820: " C_OK "up") && saw("We are 192.0.2.5; 192.0.2.0/24"));
    s_vpn = VPN_WAITING;
    shell("vpn" ENTER);
    CHECK("vpn: no answer", saw("no answer"));
    setting_set("vpn", "endpoint", rep('e', 80));
    shell("vpn" ENTER);
    CHECK("vpn: settings too long to read", saw("No tunnel yet"));
    test_vpn_psk();

    reset();
    shell("ping" ENTER);
    CHECK("ping: no host", saw("usage: ping host") && !s_pinged[0]);
    shell("ping pc.local" ENTER);
    CHECK("ping", !strcmp(s_pinged, "pc.local"));
    s_pinged[0] = '\0';
    s_net.state = NET_IDLE;
    shell("ping pc.local" ENTER);
    CHECK("ping: no Wi-Fi", saw("No Wi-Fi.") && !s_pinged[0]);

    reset();
    shell("wifi" ENTER);
    CHECK("wifi", s_wifi_screens == 1);
    s_net.state = NET_FAILED;
    shell("wifi" ENTER);
    CHECK("wifi: the chip failed", s_wifi_screens == 1 && saw("did not start"));

    // date and tz
    reset();
    board_set_tz("UTC0");
    shell("date" ENTER);
    CHECK("date", saw(" UTC") && saw("20") && !saw("The network says"));
    s_refused = true;
    s_refused_net = time(NULL) + 2 * 86400 + 100;
    shell("date" ENTER "yes" ENTER);
    CHECK("date: the network's time, taken", saw("The network says") && saw("2 days later") &&
                                                 s_takes == 1 && saw("The clock is set."));
    s_take_ok = false;
    shell("date" ENTER "yes" ENTER);
    CHECK("date: the network's time, not taken", s_takes == 2 && saw("Nothing has changed."));
    s_refused_net = time(NULL) - 5 * 3600;
    shell("date" ENTER "no" ENTER);
    CHECK("date: no", s_takes == 2 && saw("hours earlier") && saw("Nothing has changed."));

    shell("tz" ENTER);
    CHECK("tz: no zone", saw("usage: tz ZONE"));
    shell("tz CET-1CEST,M3.5.0,M10.5.0/3" ENTER);
    CHECK("tz", !strcmp(s_tz, "CET-1CEST,M3.5.0,M10.5.0/3") && (saw(" CET") || saw(" CEST")) &&
                    !saw("The network says"));
    // A zone name of any length: the date must still fit, or be left out
    shell(line("tz <%s>-1" ENTER, rep('Z', 60)));
    CHECK("tz with a long zone name: the date without it", then_saw(">-1", ", ") && !saw(" \r\n"));
    s_news = CLOCK_TOO_EARLY;
    s_news_net = INT64_MAX;
    shell(NOKEY);
    CHECK("a time too far off to be a date",
          saw("The network's time, 9223372036854775807 seconds"));
    board_set_tz("UTC0");
}

int main(void)
{
    stub_on_delay = on_delay;
    stub_on_restart = on_restart;
    stub_now_us = 1000000;
    board_set_tz("UTC0");
    test_start();
    test_line_editor();
    test_help();
    test_ssh();
    test_gates();
    test_host();
    test_claude();
    test_auto();
    test_voice();
    test_passphrase();
    test_lock();
    test_other_commands();
    test_every_command();
    reset();
    return 0;
}
