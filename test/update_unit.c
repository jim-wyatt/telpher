/*
 * PC test of main/update.c, installing new versions; run by test/update.sh.
 * (test/update_test.c checks the parts below it: manifest.c and trial_rule.h.)
 *
 * update.c is built unchanged, as on the Tab5: the headers in test/stubs stand
 * in for ESP-IDF and FreeRTOS, and this file for the rest of the app (the
 * console, SSH, settings, Wi-Fi, the tunnel, the vault) and for the OTA slots.
 * The real manifest.c, components/mldsa and libsodium are linked, and update.c
 * has two throw-away public keys that test/update.sh made (tools/publish.py
 * writes their headers). The manifests here are signed with those keys' private
 * halves, in the format publish.py writes: the test first checks that its own
 * signing gives the very text publish.py gave for the same image, and that
 * mldsa-native makes the same ML-DSA key from the seed as openssl.
 *
 * The fake OTA slot remembers what was written to it and every call, in order.
 * What matters most: every way a download can be wrong ends with nothing made
 * bootable and no restart, and only a complete image with the signed size and
 * hash, of the signed version, is ever handed to esp_ota_set_boot_partition().
 * And the trial: which failures of a new version send it back, which don't.
 * After each test, everything update.c printed must be plain text or its own
 * colours: nothing a server sends may reach the screen unchecked.
 *
 * Each test runs in a process of its own (fork), because update.c keeps its
 * state in static variables that only a restart of the Tab5 would clear. A
 * restart or going back jumps back to the test (longjmp).
 *
 *   update_unit FOLDER [nokey]
 *
 * FOLDER has seed and seed-pq (the throw-away keys' 32-byte private seeds),
 * new.img, new.man2 and new.man (an image, and the manifest2 and manifest
 * publish.py signed for it). nokey: update.c was built without keys, run only
 * the tests for that.
 */
#define _GNU_SOURCE
#include <setjmp.h>
#include <sodium.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "app.h"
#include "esp_ota_ops.h"
#include "manifest.h"
#include "mldsa_signer.h"
#include "stubs.h"
#include "update.h"
#include "update_key.h" // the throw-away ones in test/update.sh's folder, as for update.c
#include "update_key_pq.h"
#include "vault.h"
#include "vpn.h"

#define RUNNING "20261218.204512" // the version that runs
#define NEW     "20261219.093000" // the one new.img is
#define NEWER   "20261220.110000"
#define OLDER   "20261101.120000"
#define NOTE    "faster screen"

#define WAY1_MANIFEST "cyberdeck-update manifest2"
#define WAY1_OLD      "cyberdeck-update manifest"
#define WAY1_IMAGE    "cyberdeck-update image"
#define WAY2_MANIFEST "cat cyberdeck/manifest2"
#define WAY2_OLD      "cat cyberdeck/manifest"
#define WAY2_IMAGE    "cat cyberdeck/image"

/* ---- Checks ------------------------------------------------------------------ */
static const char *s_test;
static int s_failed;
static void dump_screen(void);
static void check(const char *what, bool ok, int line)
{
    if (ok) return;
    if (!s_failed) dump_screen();
    printf("     %s, line %d: %s\n", s_test, line, what);
    s_failed++;
}
#define CHECK(c) check(#c, (c), __LINE__)

/* ---- The console ------------------------------------------------------------- */
static char s_out[1 << 16]; // everything printed, in this test
static size_t s_out_len;

void con_printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(s_out + s_out_len, sizeof(s_out) - s_out_len, fmt, ap);
    va_end(ap);
    if (n > 0)
        s_out_len +=
            (size_t)n < sizeof(s_out) - s_out_len ? (size_t)n : sizeof(s_out) - 1 - s_out_len;
}
// shell.c's, with board.c's words for a full settings memory
void con_not_saved(void)
{
    con_printf("NOT SAVED\n");
}
static bool shown(const char *text)
{
    return strstr(s_out, text) != NULL;
}
static int times_shown(const char *text)
{
    int n = 0;
    for (const char *p = s_out; (p = strstr(p, text)); p++)
        n++;
    return n;
}

// The screen as text, with control characters made visible: for a failure.
static void dump_screen(void)
{
    printf("     --- screen of %s:\n     ", s_test);
    for (size_t i = 0; i < s_out_len; i++) {
        const unsigned char c = s_out[i];
        if (c == '\n')
            printf("\n     ");
        else if (c < 0x20 || c > 0x7e)
            printf("\\x%02x", c);
        else
            putchar(c);
    }
    printf("\n     ---\n");
}

// Printable ASCII, line breaks and update.c's own colours, nothing else: no
// byte from a server moves the cursor, sets the title or makes the terminal
// answer.
static bool screen_harmless(void)
{
    static const char *const colours[] = {C_DIM, C_ERR, C_OK, C_HI, C_0};
    for (size_t i = 0; i < s_out_len;) {
        const unsigned char c = s_out[i];
        if (c == 0x1b) {
            size_t k = 0;
            while (k < 5 && strncmp(s_out + i, colours[k], strlen(colours[k])))
                k++;
            if (k == 5) return false;
            i += strlen(colours[k]);
            continue;
        }
        if (c != '\n' && c != '\r' && (c < 0x20 || c > 0x7e)) return false;
        i++;
    }
    return true;
}

static bool s_questions;     // con_questions(): off while nobody may be watching
static const char *s_answer; // to every question; NULL: Ctrl+C
static int s_asked, s_asked_while_off;

bool con_ask(const char *prompt, char *out, size_t cap, bool mask)
{
    con_printf("%s", prompt);
    s_asked++;
    if (!s_questions) {
        s_asked_while_off++;
        return false;
    }
    if (!s_answer) return false;
    snprintf(out, cap, "%s", s_answer);
    return true;
}
void con_questions(bool on)
{
    s_questions = on;
}

/* ---- The rest of the shell, keys ---------------------------------------------- */
static bool s_shell_running, s_unlock_ok, s_target_ok, s_parse_ok;
static int s_unlocks, s_targets;
static int s_key_after, s_key_waits; // keys_get() gives a key at this call (0: never)

bool shell_running(void)
{
    return s_shell_running;
}
bool shell_unlock(void)
{
    s_unlocks++;
    return s_unlock_ok;
}
static void fill_target(const char *arg, ssh_target_t *t)
{
    *t = (ssh_target_t){.port = 22};
    snprintf(t->user, sizeof(t->user), "me");
    snprintf(t->host, sizeof(t->host), "%s", arg);
    snprintf(t->label, sizeof(t->label), "%s", arg);
}
bool shell_target(const char *arg, ssh_target_t *t)
{
    s_targets++;
    if (!s_target_ok) {
        con_printf("No saved host %s.\n", arg);
        return false;
    }
    fill_target(arg, t);
    return true;
}
bool shell_parse_target(const char *arg, ssh_target_t *t)
{
    if (!s_parse_ok) return false;
    fill_target(arg, t);
    return true;
}
bool keys_get(key_event_t *k, uint32_t timeout_ms)
{
    s_key_waits++;
    stub_now_us += timeout_ms * 1000LL;
    if (s_key_after && s_key_waits >= s_key_after) {
        *k = (key_event_t){.code = KEY_CHAR, .cp = 'x'};
        return true;
    }
    return false;
}

/* ---- Settings, Wi-Fi, the tunnel, the vault ------------------------------------ */
static char s_update_host[110], s_auto_host[110];
static bool s_set_ok;

bool setting_get(const char *ns, const char *key, char *out, size_t cap)
{
    const char *v = strcmp(ns, MY_SETTINGS)  ? ""
                    : !strcmp(key, "update") ? s_update_host
                    : !strcmp(key, "auto")   ? s_auto_host
                                             : "";
    snprintf(out, cap, "%s", v);
    return *v;
}
bool setting_set(const char *ns, const char *key, const char *value)
{
    if (!s_set_ok || strcmp(ns, MY_SETTINGS) || strcmp(key, "update")) return false;
    snprintf(s_update_host, sizeof(s_update_host), "%s", value ? value : "");
    return true;
}

static net_state_t s_net;
static int64_t s_net_up_at_us; // Wi-Fi comes up then (0: stays as it is)
static vpn_state_t s_vpn;
static bool s_through_tunnel; // vpn_covers() the update host
static vault_state_t s_vault;

net_info_t net_info(void)
{
    if (s_net_up_at_us && stub_now_us >= s_net_up_at_us) s_net = NET_UP;
    return (net_info_t){.state = s_net};
}
vpn_state_t vpn_state(void)
{
    return s_vpn;
}
bool vpn_covers(const char *host)
{
    return s_through_tunnel;
}
static secret_t s_psk = SECRET_NONE; // whether there is a WireGuard preshared key
secret_t vpn_psk(void)
{
    return s_psk;
}
vault_state_t vault_state(void)
{
    return s_vault;
}

/* ---- SSH ----------------------------------------------------------------------- */
// What ssh_fetch() answers, call after call. Without one left: SSH_UNREACHABLE.
typedef struct {
    ssh_result_t r;
    const void *data;
    size_t len, piece;       // handed over in pieces of this size (0: 4096)
    void (*meanwhile)(void); // runs after the first piece: what other tasks do in the meantime
} reply_t;
static reply_t s_replies[16];
static int s_nreplies, s_fetches;
static char s_commands[16][64]; // what each ssh_fetch() was asked to run
static bool s_questions_at[16]; // and whether questions were on then
static ssh_target_t s_fetched_from;
static int s_refused_pieces; // take() said no

static void reply(ssh_result_t r, const void *data, size_t len, void (*meanwhile)(void))
{
    s_replies[s_nreplies++] = (reply_t){.r = r, .data = data, .len = len, .meanwhile = meanwhile};
}

ssh_result_t ssh_fetch(const ssh_target_t *t, const char *command,
                       bool (*take)(void *ctx, const void *data, size_t n), void *ctx)
{
    const int i = s_fetches++;
    if (i < 16) {
        snprintf(s_commands[i], sizeof(s_commands[i]), "%s", command);
        s_questions_at[i] = s_questions;
    }
    s_fetched_from = *t;
    if (i >= s_nreplies) return SSH_UNREACHABLE;
    const reply_t *r = &s_replies[i];
    const size_t piece = r->piece ? r->piece : 4096;
    for (size_t at = 0; at < r->len; at += piece) {
        const size_t n = r->len - at < piece ? r->len - at : piece;
        if (!take(ctx, (const char *)r->data + at, n)) {
            s_refused_pieces++;
            return SSH_FAILED; // as ssh.c does when take() says no
        }
        if (at == 0 && r->meanwhile) r->meanwhile();
    }
    if (!r->len && r->meanwhile) r->meanwhile();
    return r->r;
}

// ssh.c counts each step a connection gets on with. Here a test moves it on,
// or s_each_second() does while the trial's task runs.
static uint32_t s_progress;
uint32_t ssh_progress(void)
{
    return s_progress;
}

/* ---- Restarts ---------------------------------------------------------------- */
// Where a restart of the Tab5 goes: the innermost step of the test that caused it.
// A stack of static places, not pointers to local ones: each step pushes one and
// pops it on every way out.
static jmp_buf s_jumps[8];
static int s_depth;
#define RESTARTED() longjmp(s_jumps[s_depth - 1], 1)
static char s_events[1024]; // the OTA calls and restarts, in order: "begin write end ..."
static int s_restarts, s_backs;

static void event(const char *e)
{
    const size_t n = strlen(s_events);
    const char *last = n ? strrchr(s_events, ' ') : NULL;
    if (last && !strcmp(last + 1, e)) return; // "write write write" is one "write"
    snprintf(s_events + n, sizeof(s_events) - n, "%s%s", n ? " " : "", e);
}

static void on_restart(void)
{
    event("restart");
    s_restarts++;
    RESTARTED();
}

/* ---- The OTA slots ---------------------------------------------------------------- */
static esp_partition_t s_running = {.address = 0x10000, .size = 4 << 20, .label = "ota_0"};
static esp_partition_t s_other = {.address = 0x410000, .size = 4 << 20, .label = "ota_1"};
static esp_partition_t s_failed_slot = {.address = 0x410000, .size = 4 << 20, .label = "ota_1"};
static bool s_have_other, s_have_failed, s_rollback_possible;
static char s_failed_version[32]; // of the version that was given up, in the other slot
static esp_ota_img_states_t s_state;
static esp_err_t s_state_err, s_begin_err, s_end_err, s_desc_err, s_boot_err, s_valid_err,
    s_back_err, s_read_err;
static size_t s_write_fails_at; // the first byte the flash can't take (SIZE_MAX: none)
static bool s_write_failed;
static uint8_t s_flash[1 << 20]; // what was written into the other slot
static size_t s_written;
static int s_begins, s_ends, s_aborts, s_boot_calls, s_valid_calls, s_writes_after_failure,
    s_misuse;
static bool s_open;                       // esp_ota_begin() gave a handle that is not closed yet
static const esp_partition_t *s_bootable; // what esp_ota_set_boot_partition() took
static uint8_t s_boot_hash[32];           // the SHA-256 of what the slot held then
static size_t s_boot_size;
#define HANDLE 42

esp_err_t esp_ota_begin(const esp_partition_t *partition, size_t image_size,
                        esp_ota_handle_t *out_handle)
{
    event("begin");
    s_begins++;
    if (partition != &s_other || image_size != OTA_WITH_SEQUENTIAL_WRITES || s_open) s_misuse++;
    if (s_begin_err) return s_begin_err;
    s_open = true;
    s_written = 0;
    *out_handle = HANDLE;
    return ESP_OK;
}
esp_err_t esp_ota_write(esp_ota_handle_t handle, const void *data, size_t size)
{
    event("write");
    if (!s_open || handle != HANDLE) {
        s_misuse++;
        return ESP_ERR_INVALID_ARG;
    }
    if (s_write_failed) s_writes_after_failure++;
    if (s_written + size > s_write_fails_at) {
        s_write_failed = true;
        return ESP_FAIL;
    }
    if (s_written + size > s_other.size || s_written + size > sizeof(s_flash))
        return ESP_ERR_INVALID_SIZE;
    memcpy(s_flash + s_written, data, size);
    s_written += size;
    return ESP_OK;
}
esp_err_t esp_ota_end(esp_ota_handle_t handle)
{
    event("end");
    if (!s_open || handle != HANDLE) s_misuse++;
    s_open = false; // also when the image is not valid: ESP-IDF frees the handle either way
    s_ends++;
    return s_end_err;
}
esp_err_t esp_ota_abort(esp_ota_handle_t handle)
{
    event("abort");
    if (!s_open || handle != HANDLE) s_misuse++;
    s_open = false;
    s_aborts++;
    return ESP_OK;
}
esp_err_t esp_ota_set_boot_partition(const esp_partition_t *partition)
{
    event("boot");
    s_boot_calls++;
    if (s_open || partition != &s_other) s_misuse++; // before esp_ota_end() checked it
    if (s_boot_err) return s_boot_err;
    s_bootable = partition;
    s_boot_size = s_written;
    crypto_hash_sha256(s_boot_hash, s_flash, s_written);
    return ESP_OK;
}
const esp_partition_t *esp_ota_get_running_partition(void)
{
    return &s_running;
}
const esp_partition_t *esp_ota_get_next_update_partition(const esp_partition_t *start_from)
{
    if (start_from) s_misuse++;
    return s_have_other ? &s_other : NULL;
}
// The version in an image is in its first line here, "IMG <version>": the fake
// stand-in for the app description that ESP-IDF finds in a real one.
esp_err_t esp_ota_get_partition_description(const esp_partition_t *partition, esp_app_desc_t *d)
{
    memset(d, 0, sizeof(*d));
    if (partition == &s_failed_slot) {
        snprintf(d->version, sizeof(d->version), "%s", s_failed_version);
        return ESP_OK;
    }
    event("desc");
    if (partition != &s_other) s_misuse++;
    if (s_desc_err) return s_desc_err;
    if (s_written < 4 + VERSION_LEN || memcmp(s_flash, "IMG ", 4)) return ESP_ERR_NOT_FOUND;
    memcpy(d->version, s_flash + 4, VERSION_LEN);
    return ESP_OK;
}
// What the slot holds: here everything that was written to it, or before_is() put there
esp_err_t esp_partition_read(const esp_partition_t *partition, size_t src_offset, void *dst,
                             size_t size)
{
    if (partition != &s_other || src_offset + size > sizeof(s_flash)) s_misuse++;
    if (s_read_err) return s_read_err;
    memcpy(dst, s_flash + src_offset, size);
    return ESP_OK;
}
esp_err_t esp_ota_get_state_partition(const esp_partition_t *partition, esp_ota_img_states_t *state)
{
    if (partition != &s_running) s_misuse++;
    if (s_state_err) return s_state_err;
    *state = s_state;
    return ESP_OK;
}
const esp_partition_t *esp_ota_get_last_invalid_partition(void)
{
    return s_have_failed ? &s_failed_slot : NULL;
}
esp_err_t esp_ota_mark_app_valid_cancel_rollback(void)
{
    s_valid_calls++;
    return s_valid_err;
}
esp_err_t esp_ota_mark_app_invalid_rollback_and_reboot(void)
{
    event("back");
    s_backs++;
    if (s_back_err) return s_back_err;
    RESTARTED(); // the bootloader starts the version before
}
bool esp_ota_check_rollback_is_possible(void)
{
    return s_rollback_possible;
}

const esp_app_desc_t *esp_app_get_description(void)
{
    static const esp_app_desc_t d = {.version = RUNNING};
    return &d;
}

/* ---- Running update.c --------------------------------------------------------- */
// `update ARGS` at the console. True: the Tab5 restarted (or went back).
static bool update(const char *args)
{
    char line[200], *argv[8];
    int argc = 0;
    snprintf(line, sizeof(line), "update %s", args);
    for (char *p = strtok(line, " "); p && argc < 8; p = strtok(NULL, " "))
        argv[argc++] = p;
    if (setjmp(s_jumps[s_depth++]) == 0) {
        cmd_update(argc, argv);
        s_depth--;
        return false;
    }
    s_depth--;
    return true;
}

// The shell, free between commands, calls update_trial_check(). True: restarted.
static bool trial_check(void)
{
    if (setjmp(s_jumps[s_depth++]) == 0) {
        update_trial_check();
        s_depth--;
        return false;
    }
    s_depth--;
    return true;
}

// The trial's task, which update_start() made, runs as FreeRTOS would run it,
// for at most so many seconds. Each of its seconds, s_each_second() may change
// the world it looks at.
enum { TASK_RUNS = 1, TASK_ENDED, TASK_WENT_BACK };
static jmp_buf s_task_jump;
static bool s_in_task;
static int64_t s_task_until_us, s_task_ended_us;
static void (*s_each_second)(int64_t now_s);

static void on_delay(TickType_t ticks)
{
    if (s_each_second) s_each_second(stub_now_us / 1000000);
    if (s_in_task && stub_now_us > s_task_until_us) longjmp(s_task_jump, TASK_RUNS);
}
static void on_task_end(void)
{
    s_task_ended_us = stub_now_us;
    longjmp(s_task_jump, TASK_ENDED);
}

static int run_task(int seconds)
{
    volatile int end = TASK_WENT_BACK;
    if (!stub_task_fn) return 0;
    s_task_until_us = stub_now_us + seconds * 1000000LL;
    if (setjmp(s_jumps[s_depth++]) == 0) {
        s_in_task = true;
        switch (setjmp(s_task_jump)) {
        case 0:          stub_task_fn(NULL); break; // returns only by a jump
        case TASK_ENDED: end = TASK_ENDED; break;
        default:         end = TASK_RUNS;
        }
    }
    s_in_task = false;
    s_depth--;
    return end;
}

/* ---- The files: images and signed manifests ------------------------------------ */
static uint8_t s_image[200000]; // new.img: "IMG " NEW "\n" and then bytes
static size_t s_image_len;
static uint8_t s_image_hash[32];
static char s_publish_manifest[MANIFEST2_MAX]; // the manifest2 that publish.py signed for it
static size_t s_publish_len;
static char s_publish_old[MANIFEST_MAX]; // and the manifest for older versions
static size_t s_publish_old_len;
static uint8_t s_sk[64], s_forger_sk[64]; // the throw-away key, and a key nobody trusts
static uint8_t s_sk_pq[SIGNER_SECRET_LEN], s_forger_sk_pq[SIGNER_SECRET_LEN]; // the same for ML-DSA

static size_t load(const char *dir, const char *name, void *out, size_t cap)
{
    char path[4096];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("can't read %s\n", path);
        exit(2);
    }
    const size_t n = fread(out, 1, cap, f);
    fclose(f);
    return n;
}

// A manifest2 as tools/publish.py writes it: these lines, then the signature of
// all of them with sk, then the ML-DSA signature of all that with s_sk_pq. So
// with a forger's sk, the second signature is still right.
static size_t sign(char *out, size_t cap, const char *body, const uint8_t *sk)
{
    uint8_t sig[crypto_sign_BYTES];
    char b64[sodium_base64_ENCODED_LEN(crypto_sign_BYTES, sodium_base64_VARIANT_ORIGINAL)];
    crypto_sign_detached(sig, NULL, (const uint8_t *)body, strlen(body), sk);
    sodium_bin2base64(b64, sizeof(b64), sig, sizeof(sig), sodium_base64_VARIANT_ORIGINAL);
    const int n = snprintf(out, cap, "%ssig %s\n", body, b64);
    if (n <= 0 || (size_t)n + MLDSA65_SIG_LEN > cap) {
        printf("no room for a signed manifest\n");
        exit(2);
    }
    signer_sign((uint8_t *)out + n, out, n, MANIFEST2_CONTEXT, s_sk_pq);
    return n + MLDSA65_SIG_LEN;
}

// Signed for an image of size bytes with this hash.
static size_t manifest_for(char *out, size_t cap, const char *version, size_t size,
                           const uint8_t hash[32], const char *note, const uint8_t *sk)
{
    char body[MANIFEST_MAX], hex[65];
    sodium_bin2hex(hex, sizeof(hex), hash, 32);
    snprintf(body, sizeof(body),
             "tab5-cyberdeck-update 1\nversion %s\nsize %zu\nsha256 %s\nnote %s\n", version, size,
             hex, note);
    return sign(out, cap, body, sk);
}

// The manifest of `update` in this test, with the image or not. Static: ssh_fetch()
// hands it over after the function that made it has returned.
static char s_man[MANIFEST2_MAX + 100];
static size_t s_man_len;

static void offer(const char *version, size_t size, const uint8_t hash[32], const char *note,
                  const uint8_t *sk)
{
    s_man_len = manifest_for(s_man, sizeof(s_man), version, size, hash, note, sk);
    reply(SSH_ENDED, s_man, s_man_len, NULL);
}
static void offer_new(void)
{
    offer(NEW, s_image_len, s_image_hash, NOTE, s_sk);
}

/* ---- Every test starts from this ---------------------------------------------- */
static void reset(void)
{
    s_out_len = 0;
    s_out[0] = '\0';
    s_questions = true;
    s_answer = "yes";
    s_shell_running = s_unlock_ok = s_target_ok = s_parse_ok = s_set_ok = true;
    snprintf(s_update_host, sizeof(s_update_host), "builds");
    s_auto_host[0] = '\0';
    s_net = NET_UP;
    s_vpn = VPN_NONE;
    s_psk = SECRET_NONE;
    s_vault = VAULT_OFF;
    s_have_other = s_rollback_possible = true;
    s_state = ESP_OTA_IMG_VALID;
    s_write_fails_at = SIZE_MAX;
    stub_now_us = 0;
    stub_on_restart = on_restart;
    stub_on_delay = on_delay;
    stub_on_task_end = on_task_end;
    stub_task_fn = NULL;
}

// Another attempt in the same test: new answers, the counts from 0.
static void again(void)
{
    s_out_len = 0;
    s_out[0] = '\0';
    s_nreplies = s_fetches = s_begins = s_aborts = s_ends = s_boot_calls = s_refused_pieces = 0;
    s_events[0] = '\0';
}

// The running version stays: nothing was made bootable, nothing restarted, and
// a slot that was begun was closed again, once.
static void nothing_bootable(int line)
{
    check("nothing made bootable", s_bootable == NULL && s_restarts == 0 && s_backs == 0, line);
    check("the slot is closed", !s_open && (s_begins == 0 || s_aborts + s_ends == 1), line);
}
#define NOTHING_BOOTABLE() nothing_bootable(__LINE__)

// Asked, said yes, and it went no further than the download.
static void downloaded_nothing_good(int line)
{
    nothing_bootable(line);
    check("the download began", s_begins == 1 && s_fetches == 2, line);
    check("given up", s_aborts == 1 && s_boot_calls == 0, line);
}
#define DOWNLOADED_NOTHING_GOOD() downloaded_nothing_good(__LINE__)

/* ---- The tests: what is installed --------------------------------------------- */
static void t_signer_is_publish(void)
{
    // Ed25519 signatures are deterministic: same key, same text, same bytes. ML-DSA's
    // as openssl makes them are not, so only that part differs.
    char m[MANIFEST2_MAX];
    const size_t n = manifest_for(m, sizeof(m), NEW, s_image_len, s_image_hash, NOTE, s_sk);
    CHECK(n == s_publish_len && !memcmp(m, s_publish_manifest, n - MLDSA65_SIG_LEN));
    CHECK(n - MLDSA65_SIG_LEN == s_publish_old_len && !memcmp(m, s_publish_old, s_publish_old_len));
}

static void t_installs_a_genuine_update(void)
{
    reply(SSH_ENDED, s_publish_manifest, s_publish_len, NULL); // publish.py's own
    reply(SSH_ENDED, s_image, s_image_len, NULL);
    CHECK(update("")); // it restarts
    CHECK(!strcmp(s_commands[0], WAY1_MANIFEST) && !strcmp(s_commands[1], WAY1_IMAGE));
    CHECK(!strcmp(s_fetched_from.label, "builds"));
    CHECK(shown("This is version " RUNNING ".\n"));
    CHECK(shown("New version " C_HI NEW C_0 ", 68 KB: " NOTE "\n"));
    CHECK(shown("Install it and restart? (yes/no) "));
    CHECK(!shown("tried before"));
    // Checked completely before it is made the one to start, and only then restarted.
    CHECK(!strcmp(s_events, "begin write end desc boot restart"));
    CHECK(s_bootable == &s_other && s_boot_calls == 1 && s_aborts == 0 && s_ends == 1);
    CHECK(s_boot_size == s_image_len && !memcmp(s_boot_hash, s_image_hash, 32));
    CHECK(shown(C_OK "Installed" C_0 ": 68 KB in 0 s.\n"));
    CHECK(shown("Restarting...\n"));
    // The progress goes up to 100 % and ends its line; the first piece is 5 %.
    CHECK(shown("\r  [########################################] 100 %\n"));
    CHECK(shown("\r  [##......................................]   5 %"));
}

static void t_second_way(void)
{
    reply(SSH_FAILED, "sh: cyberdeck-update: not found", 31, NULL); // an ordinary account
    reply(SSH_ENDED, s_publish_manifest, s_publish_len, NULL);
    reply(SSH_ENDED, s_image, s_image_len, NULL);
    CHECK(update(""));
    CHECK(!strcmp(s_commands[0], WAY1_MANIFEST) && !strcmp(s_commands[1], WAY2_MANIFEST));
    CHECK(!strcmp(s_commands[2], WAY2_IMAGE)); // the image the same way
    CHECK(s_bootable == &s_other);
    CHECK(!shown("not found")); // what the first way printed is not the manifest, and not shown
}

static void t_first_way_partial(void)
{
    // Half a manifest and then a failure must not stay in front of the next one.
    reply(SSH_FAILED, s_publish_manifest, 100, NULL);
    reply(SSH_ENDED, s_publish_manifest, s_publish_len, NULL);
    reply(SSH_ENDED, s_image, s_image_len, NULL);
    CHECK(update(""));
    CHECK(s_bootable == &s_other);
}

static void t_no_manifest(void)
{
    static const ssh_result_t results[] = {SSH_LOST, SSH_UNREACHABLE, SSH_REFUSED,
                                           SSH_SIGNATURE_REFUSED};
    for (int i = 0; i < 4; i++) {
        again();
        reply(results[i], s_publish_manifest, 50, NULL);
        CHECK(!update(""));
        CHECK(s_fetches == 1); // the server is there: no second way
        CHECK(shown("No update information from builds.\n"));
        CHECK(!shown("manifest2")); // we don't know that it isn't there
    }
    // Not there: the command failed, or a server's `case` without it said nothing.
    // The old manifest is not even asked for, although it would come.
    for (int i = 0; i < 2; i++) {
        again();
        reply(i ? SSH_ENDED : SSH_FAILED, "", 0, NULL);
        reply(i ? SSH_ENDED : SSH_FAILED, "", 0, NULL);
        reply(SSH_ENDED, s_publish_old, s_publish_old_len, NULL);
        CHECK(!update(""));
        CHECK(s_fetches == 2 && shown("No update information from builds.\n"));
        CHECK(!strcmp(s_commands[0], WAY1_MANIFEST) && !strcmp(s_commands[1], WAY2_MANIFEST));
        CHECK(shown("This version needs the file " C_HI "manifest2" C_0 " there"));
    }
    CHECK(s_begins == 0 && s_asked == 0);
    NOTHING_BOOTABLE();
}

static void t_manifest_too_long(void)
{
    static char big[MANIFEST2_MAX + 1];
    memset(big, 'x', sizeof(big));
    reply(SSH_ENDED, big, sizeof(big), NULL);
    reply(SSH_ENDED, big, sizeof(big), NULL);
    CHECK(!update(""));
    CHECK(s_refused_pieces == 2 && shown("No update information"));
    s_fetches = s_nreplies = 0;
    s_replies[s_nreplies++] =
        (reply_t){.r = SSH_ENDED, .data = big, .len = sizeof(big), .piece = 1};
    s_replies[s_nreplies++] =
        (reply_t){.r = SSH_ENDED, .data = big, .len = sizeof(big), .piece = 1};
    CHECK(!update(""));
    CHECK(s_refused_pieces == 4);
    CHECK(s_begins == 0);
    NOTHING_BOOTABLE();
}

static void t_not_signed(void)
{
    static char texts[16][MANIFEST2_MAX + 100];
    size_t lens[16];
    const char *whats[16];
    const uint8_t other_hash[32] = {1};
    int n = 0;
    // Signed with a key that isn't ours
    lens[n] =
        manifest_for(texts[n], sizeof(texts[n]), NEW, s_image_len, s_image_hash, NOTE, s_forger_sk);
    whats[n++] = "Ed25519 forged, ML-DSA right";
    // The other way round
    memcpy(texts[n], s_publish_old, s_publish_old_len);
    signer_sign((uint8_t *)texts[n] + s_publish_old_len, s_publish_old, s_publish_old_len,
                MANIFEST2_CONTEXT, s_forger_sk_pq);
    lens[n] = s_publish_len;
    whats[n++] = "Ed25519 right, ML-DSA forged";
    // What someone who can forge Ed25519 would send: without the second signature
    memcpy(texts[n], s_publish_old, s_publish_old_len);
    lens[n] = s_publish_old_len;
    whats[n++] = "the old manifest";
    memcpy(texts[n], s_publish_manifest, s_publish_len);
    memset(texts[n] + s_publish_old_len, 0, MLDSA65_SIG_LEN);
    lens[n] = s_publish_len;
    whats[n++] = "zeros for the second signature";
    // Ours, one bit changed
    memcpy(texts[n], s_publish_manifest, s_publish_len);
    texts[n][30] ^= 1;
    lens[n] = s_publish_len;
    whats[n++] = "a bit changed";
    // Ours, with a byte more or less
    memcpy(texts[n], s_publish_manifest, s_publish_len);
    texts[n][s_publish_len] = '\n';
    lens[n] = s_publish_len + 1;
    whats[n++] = "a line more";
    memcpy(texts[n], s_publish_manifest, s_publish_len);
    lens[n] = s_publish_len - 1;
    whats[n++] = "cut short";
    // Signed by us, but not what this version reads
    lens[n] = sign(texts[n], sizeof(texts[n]),
                   "tab5-cyberdeck-update 2\nversion " NEW "\nsize 5\nsha256 00\nnote x\n", s_sk);
    whats[n++] = "another format";
    lens[n] = sign(texts[n], sizeof(texts[n]), "version " NEW "\n", s_sk);
    whats[n++] = "no header";
    lens[n] =
        manifest_for(texts[n], sizeof(texts[n]), "2026121909300", 5000, other_hash, NOTE, s_sk);
    whats[n++] = "a bad version";
    lens[n] = manifest_for(texts[n], sizeof(texts[n]), NEW, 0, other_hash, NOTE, s_sk);
    whats[n++] = "size 0";
    lens[n] = manifest_for(texts[n], sizeof(texts[n]), NEW, 17u << 20, other_hash, NOTE, s_sk);
    whats[n++] = "too big for any slot";
    // Unsigned junk
    lens[n] = snprintf(texts[n], sizeof(texts[n]), "<html>Not found</html>\n");
    whats[n++] = "a web page";
    for (int i = 0; i < n; i++) {
        again();
        reply(SSH_ENDED, texts[i], lens[i], NULL);
        CHECK(!update(""));
        check(whats[i],
              shown(C_ERR "The update is not signed with the right keys." C_0
                          " Not installing it.\n") &&
                  s_fetches == 1,
              __LINE__);
    }
    CHECK(s_begins == 0 && s_asked == 0);
    NOTHING_BOOTABLE();
}

static void t_not_newer(void)
{
    offer(OLDER, s_image_len, s_image_hash, NOTE, s_sk);
    CHECK(!update(""));
    CHECK(shown("The one on offer is older (" OLDER "). Nothing to do.\n"));
    s_nreplies = s_fetches = 0;
    offer(RUNNING, s_image_len, s_image_hash, NOTE, s_sk);
    CHECK(!update(""));
    CHECK(shown("That is the newest there is.\n"));
    CHECK(s_begins == 0 && s_asked == 0 && s_fetches == 1);
    NOTHING_BOOTABLE();
}

// Text that would do something to a terminal, in every field a server could
// fill: signed with our key or not, it is refused, and none of it is shown.
static void t_hostile_text(void)
{
    static char texts[4][MANIFEST2_MAX];
    size_t lens[4];
    lens[0] = manifest_for(texts[0], sizeof(texts[0]), NEW, s_image_len, s_image_hash,
                           "\x1b]0;owned\x07 \x1b[2J", s_sk);
    lens[1] = manifest_for(texts[1], sizeof(texts[1]), NEW "\x1b[5n", s_image_len, s_image_hash,
                           NOTE, s_sk);
    lens[2] = manifest_for(texts[2], sizeof(texts[2]), NEW, s_image_len, s_image_hash,
                           "caf\xc3\xa9 \x9b"
                           "2J",
                           s_sk);
    snprintf(texts[3], sizeof(texts[3]), "\x1b]52;c;cm0gLXJm\x07\x1bP+q\x1b\\\r\n");
    lens[3] = strlen(texts[3]);
    for (int i = 0; i < 4; i++) {
        s_nreplies = s_fetches = 0; // the screen stays: none of it may be there
        reply(SSH_ENDED, texts[i], lens[i], NULL);
        CHECK(!update(""));
    }
    CHECK(times_shown("not signed with the right keys") == 4);
    CHECK(!shown("owned") && !shown("cm0g") && !shown("caf"));
    CHECK(s_begins == 0);
    NOTHING_BOOTABLE();
}

static void t_asks_first(void)
{
    offer_new();
    s_answer = "no";
    CHECK(!update(""));
    s_answer = NULL; // Ctrl+C
    s_nreplies = s_fetches = 0;
    offer_new();
    CHECK(!update(""));
    s_answer = "";
    s_nreplies = s_fetches = 0;
    offer_new();
    CHECK(!update(""));
    CHECK(s_asked == 3 && s_begins == 0 && s_fetches == 1);
    s_answer = "Yes";
    s_nreplies = s_fetches = 0;
    offer_new();
    reply(SSH_ENDED, s_image, s_image_len, NULL);
    CHECK(update(""));
    CHECK(s_bootable == &s_other);
}

static void t_tried_before(void)
{
    s_have_failed = true;
    snprintf(s_failed_version, sizeof(s_failed_version), "%s", NEW);
    offer_new();
    s_answer = "no";
    CHECK(!update(""));
    CHECK(shown(C_ERR "This version was tried before, and did not stay." C_0 "\n"));
    again();
    snprintf(s_failed_version, sizeof(s_failed_version), "%s", OLDER);
    s_nreplies = s_fetches = 0;
    offer_new();
    CHECK(!update(""));
    CHECK(!shown("tried before"));
    NOTHING_BOOTABLE();
}

static void t_no_room(void)
{
    s_other.size = s_image_len - 1;
    offer_new();
    CHECK(!update(""));
    CHECK(shown(C_ERR "There is no room for it." C_0));
    s_have_other = false;
    s_nreplies = s_fetches = 0;
    offer_new();
    CHECK(!update(""));
    CHECK(times_shown("There is no room for it.") == 2);
    CHECK(s_begins == 0 && s_fetches == 1);
    NOTHING_BOOTABLE();
}

static void t_cant_begin(void)
{
    s_begin_err = ESP_ERR_NO_MEM;
    offer_new();
    CHECK(!update(""));
    CHECK(shown(C_ERR "Can't write: ESP_ERR_NO_MEM" C_0 "\n"));
    CHECK(s_fetches == 1 && s_aborts == 0); // no handle to give back
    CHECK(s_bootable == NULL && s_restarts == 0 && s_boot_calls == 0);
}

// The image as it comes, wrong in some way: each ends before esp_ota_end(),
// with the slot given up.
static void wrong_image(const uint8_t *data, size_t len, ssh_result_t r, const char *why, int line)
{
    again();
    offer_new();
    reply(r, data, len, NULL);
    check("no restart", !update(""), line);
    check(why, shown(why), line);
    check("not made bootable", s_ends == 0 && !strstr(s_events, "boot") && !strstr(s_events, "end"),
          line);
    downloaded_nothing_good(line);
}

static void t_short_image(void)
{
    wrong_image(s_image, s_image_len - 1, SSH_ENDED, C_ERR "The download is not complete." C_0 "\n",
                __LINE__);
}
static void t_empty_image(void)
{
    wrong_image(s_image, 0, SSH_ENDED, "The download is not complete.", __LINE__);
}
static void t_long_image(void)
{
    static uint8_t more[sizeof(s_image) + 1];
    memcpy(more, s_image, s_image_len);
    more[s_image_len] = 'x';
    wrong_image(more, s_image_len + 1, SSH_ENDED, "The download is not complete.", __LINE__);
    CHECK(s_written <= s_image_len && s_refused_pieces == 1); // not a byte more than was signed
}
static void t_image_breaks_off(void)
{
    wrong_image(s_image, s_image_len / 2, SSH_LOST, "The download is not complete.", __LINE__);
}
static void t_image_ctrl_c(void)
{
    // ssh.c ends with SSH_FAILED on Ctrl+C, also when everything had come
    wrong_image(s_image, s_image_len, SSH_FAILED, "The download is not complete.", __LINE__);
}
static void t_image_not_there(void)
{
    wrong_image(NULL, 0, SSH_FAILED, "The download is not complete.", __LINE__);
}

static void t_wrong_hash(void)
{
    static uint8_t bad[sizeof(s_image)];
    const size_t at[] = {0, 4, 19, 20, 4095, 4096, s_image_len / 2, s_image_len - 1};
    for (size_t i = 0; i < sizeof(at) / sizeof(at[0]); i++) {
        memcpy(bad, s_image, s_image_len);
        bad[at[i]] ^= 0x80;
        wrong_image(bad, s_image_len, SSH_ENDED,
                    C_ERR "This is not the image that was signed." C_0 "\n", __LINE__);
    }
}

// The signed size and the image disagree, the hash fits the image.
static void t_wrong_size(void)
{
    offer(NEW, s_image_len + 10, s_image_hash, NOTE, s_sk);
    reply(SSH_ENDED, s_image, s_image_len, NULL);
    CHECK(!update(""));
    CHECK(shown("The download is not complete."));
    CHECK(s_aborts == 1);
    again();
    offer(NEW, s_image_len - 10, s_image_hash, NOTE, s_sk);
    reply(SSH_ENDED, s_image, s_image_len, NULL);
    CHECK(!update(""));
    CHECK(shown("The download is not complete."));
    CHECK(s_aborts == 1 && s_written <= s_image_len - 10);
    CHECK(s_ends == 0 && s_boot_calls == 0);
    NOTHING_BOOTABLE();
}

static void t_write_fails(void)
{
    s_write_fails_at = 10000;
    offer_new();
    reply(SSH_ENDED, s_image, s_image_len, NULL);
    CHECK(!update(""));
    CHECK(shown(C_ERR "Writing failed: ESP_FAIL" C_0 "\n"));
    CHECK(s_writes_after_failure == 0); // it stopped there
    CHECK(!shown("not complete"));      // the first cause is the one shown
    CHECK(s_ends == 0);
    DOWNLOADED_NOTHING_GOOD();
}

// Complete and as signed, but ESP-IDF refuses it: closed, not made bootable.
static void damaged(esp_err_t *err, esp_err_t value, const char *name, int line)
{
    *err = value;
    offer_new();
    reply(SSH_ENDED, s_image, s_image_len, NULL);
    check("no restart", !update(""), line);
    char text[100];
    snprintf(text, sizeof(text), C_ERR "The image is damaged: %s" C_0 "\n", name);
    check(name, shown(text), line);
    check("closed once", s_ends == 1 && s_aborts == 0, line);
    nothing_bootable(line);
}
static void t_end_refuses(void)
{
    damaged(&s_end_err, ESP_ERR_OTA_VALIDATE_FAILED, "ESP_ERR_OTA_VALIDATE_FAILED", __LINE__);
}
static void t_no_description(void)
{
    damaged(&s_desc_err, ESP_ERR_NOT_FOUND, "ESP_ERR_NOT_FOUND", __LINE__);
}
static void t_boot_refuses(void)
{
    damaged(&s_boot_err, ESP_ERR_INVALID_ARG, "ESP_ERR_INVALID_ARG", __LINE__);
    CHECK(s_boot_calls == 1 && !strcmp(s_events, "begin write end desc boot"));
}

// Signed by us, image and hash as signed, but the image is another version
// than the manifest says: a mistake when publishing, or an old image signed
// again as a new one.
static void t_version_differs(void)
{
    offer(NEWER, s_image_len, s_image_hash, NOTE, s_sk);
    reply(SSH_ENDED, s_image, s_image_len, NULL);
    CHECK(!update(""));
    CHECK(shown("The image is damaged: ESP_ERR_INVALID_VERSION"));
    CHECK(s_boot_calls == 0 && !strcmp(s_events, "begin write end desc"));
    NOTHING_BOOTABLE();
}

// The smallest image there may be, one byte: no division by zero in the progress.
static void t_one_byte(void)
{
    static const uint8_t one = 'I';
    uint8_t hash[32];
    crypto_hash_sha256(hash, &one, 1);
    offer(NEW, 1, hash, NOTE, s_sk);
    reply(SSH_ENDED, &one, 1, NULL);
    CHECK(!update(""));
    CHECK(shown("100 %") && shown("The image is damaged: ESP_ERR_NOT_FOUND")); // no "IMG" line
    NOTHING_BOOTABLE();
}

/* ---- The tests: the command ----------------------------------------------------- */
static void t_where_from(void)
{
    s_update_host[0] = '\0';
    CHECK(!update(""));
    CHECK(shown("Where do updates come from? " C_HI "update from NAME" C_0 " (a saved host)\n"));
    CHECK(s_fetches == 0);
    snprintf(s_auto_host, sizeof(s_auto_host), "home");
    offer(RUNNING, s_image_len, s_image_hash, NOTE, s_sk);
    CHECK(!update(""));
    CHECK(s_fetches == 1 && !strcmp(s_fetched_from.label, "home")); // the host `auto` connects to
    snprintf(s_update_host, sizeof(s_update_host), "builds");
    s_target_ok = false;
    CHECK(!update(""));
    CHECK(s_fetches == 1 && shown("No saved host builds."));
}

static void t_update_from(void)
{
    s_unlock_ok = false;
    CHECK(!update("from elsewhere"));
    CHECK(!strcmp(s_update_host, "builds") && s_unlocks == 1); // not without the passphrase
    CHECK(!shown("Updates come from"));
    s_unlock_ok = true;
    CHECK(!update("from elsewhere"));
    CHECK(!strcmp(s_update_host, "elsewhere") && shown("Updates come from elsewhere.\n") &&
          !shown("NOT SAVED"));
    s_set_ok = false;
    again();
    CHECK(!update("from third"));
    CHECK(!shown("Updates come from") && shown("NOT SAVED")); // not saved, and said
    CHECK(s_fetches == 0);
}

static void t_usage(void)
{
    CHECK(!update("now"));
    CHECK(!update("from"));
    CHECK(!update("keep it"));
    CHECK(times_shown("usage: update") == 3 && s_fetches == 0);
}

static void t_back(void)
{
    s_rollback_possible = false;
    CHECK(!update("back"));
    CHECK(shown("There is no earlier version to go back to.\n") && s_unlocks == 0);
    s_rollback_possible = true;
    s_unlock_ok = false;
    CHECK(!update("back"));
    CHECK(s_asked == 0 && s_backs == 0);
    s_unlock_ok = true;
    s_answer = "no";
    CHECK(!update("back"));
    CHECK(s_asked == 1 && s_backs == 0);
    s_answer = "yes";
    CHECK(update("back"));
    CHECK(s_backs == 1 && shown("Restarting...\n"));
    s_back_err = ESP_FAIL;
    CHECK(!update("back"));
    CHECK(s_backs == 2 && shown(C_ERR "That failed." C_0 "\n"));
    CHECK(s_restarts == 0 && s_bootable == NULL);
    CHECK(!shown("preshared key"));
}

// The version before, as its app description says: "IMG <version>" (the fake
// esp_ota_get_partition_description() above).
static void before_is(const char *version)
{
    s_written = (size_t)snprintf((char *)s_flash, sizeof(s_flash), "IMG %s", version);
}

// A version from before the second signature, or one that can't be read: going
// back is still possible, but only after a warning. The version says so itself,
// at a fixed place in its image (app_notes in update.c).
static void t_back_to_one_signature(void)
{
#define WARNING "The version before does not check both signatures on updates."
    uint8_t *const notes = s_flash + 288; // behind the headers and the app description
    s_answer = "no";
    CHECK(!update("back"));
    CHECK(shown(WARNING) && s_asked == 1 && s_backs == 0);
    again();
    s_answer = "yes";
    CHECK(update("back"));
    CHECK(shown(WARNING) && s_backs == 1);
    // What this very build has there: the same bytes, so a later version finds them
    extern const uint8_t app_notes[];
    CHECK(!memcmp(app_notes, "telpher-app\0\2\0\0\0", 16));
    memcpy(notes, app_notes, 16);
    again();
    CHECK(update("back"));
    CHECK(!shown(WARNING) && s_backs == 2);
    again();
    notes[12] = 0; // built without keys
    CHECK(update("back"));
    CHECK(shown(WARNING));
    again();
    memcpy(notes, app_notes, 16);
    notes[0] ^= 1; // something else is there
    CHECK(update("back"));
    CHECK(shown(WARNING));
    again();
    memcpy(notes, app_notes, 16);
    s_read_err = ESP_FAIL;
    CHECK(update("back"));
    CHECK(shown(WARNING));
    s_read_err = ESP_OK;
    again();
    s_have_other = false;
    CHECK(update("back"));
    CHECK(shown(WARNING));
}

// Versions before VPN_PSK_SINCE know no WireGuard preshared key: going back to
// one is still possible, but only after a warning.
static void t_back_with_psk(void)
{
    s_psk = SECRET_OK;
    before_is(OLDER);
    s_answer = "no";
    CHECK(!update("back"));
    CHECK(s_asked == 1 && s_backs == 0 &&
          shown("The version before knows no WireGuard preshared key") && shown("vpn psk off"));
    again();
    s_answer = "yes";
    CHECK(update("back"));
    CHECK(s_backs == 1 && shown("knows no WireGuard preshared key"));

    again();
    before_is("20261219.154216"); // the first one that knows it
    CHECK(update("back"));
    CHECK(s_backs == 2 && !shown("preshared key"));
    again();
    before_is(NEWER);
    CHECK(update("back"));
    CHECK(s_backs == 3 && !shown("preshared key"));

    again();
    s_written = 0; // can't be read: counts as older
    CHECK(update("back"));
    CHECK(s_backs == 4 && shown("knows no WireGuard preshared key"));
    again();
    before_is(OLDER);
    s_psk = SECRET_NONE; // nothing to lose
    CHECK(update("back"));
    CHECK(s_backs == 5 && !shown("preshared key"));
}

/* ---- The tests: the trial ------------------------------------------------------- */
static void start_trial(void)
{
    s_state = ESP_OTA_IMG_PENDING_VERIFY;
    update_start();
}

static void t_not_a_trial(void)
{
    update_start();
    CHECK(!update_on_trial() && stub_task_fn == NULL);
    CHECK(!strcmp(update_version(), RUNNING));
    s_state_err = ESP_ERR_NOT_FOUND; // can't read otadata: no trial
    s_state = ESP_OTA_IMG_PENDING_VERIFY;
    update_start();
    CHECK(!update_on_trial() && stub_task_fn == NULL);
    CHECK(!trial_check());
    CHECK(s_fetches == 0 && s_out_len == 0);
    CHECK(!update("keep"));
    CHECK(shown("This version isn't on trial.\n") && s_valid_calls == 0);
}

static void t_trial_starts(void)
{
    start_trial();
    CHECK(update_on_trial());
    CHECK(stub_task_fn != NULL && !strcmp(stub_task_name, "trial") && stub_task_stack == 4096);
    // `update` doesn't install anything while a version is on trial
    offer_new();
    CHECK(!update(""));
    CHECK(shown("This is version " RUNNING ", on trial.\n") && shown("update keep"));
    CHECK(s_fetches == 0);
}

// Kept only once both: the update path proved itself, and ten good seconds.
static void t_proved(void)
{
    start_trial();
    CHECK(run_task(60) == TASK_RUNS); // good seconds alone are not enough
    CHECK(s_valid_calls == 0 && update_on_trial());
    reply(SSH_ENDED, s_publish_manifest, s_publish_len, NULL);
    CHECK(!trial_check());
    CHECK(shown("Version " RUNNING " is on trial: can it still fetch updates from builds?\n"));
    CHECK(shown(C_OK "It can." C_0 "\n"));
    CHECK(s_fetches == 1 && !strcmp(s_commands[0], WAY1_MANIFEST));
    CHECK(!s_questions_at[0] &&
          s_questions);   // nothing asked during the check, questions back on after
    CHECK(s_begins == 0); // the check only fetches the manifest
    const int64_t t0 = stub_now_us;
    CHECK(run_task(60) == TASK_ENDED);
    CHECK(s_valid_calls == 1 && !update_on_trial());
    CHECK(s_task_ended_us - t0 >= 9000000 && s_task_ended_us - t0 <= 11000000);
    CHECK(!trial_check() && s_fetches == 1); // decided
    CHECK(s_backs == 0);
}

// Which version is offered doesn't matter, only that it is genuine.
static void t_proved_by_older(void)
{
    start_trial();
    offer(OLDER, 100, s_image_hash, "x", s_sk);
    CHECK(!trial_check());
    CHECK(shown("It can."));
    CHECK(run_task(60) == TASK_ENDED && s_valid_calls == 1);
}

static void t_trial_second_way(void)
{
    start_trial();
    reply(SSH_FAILED, "", 0, NULL);
    reply(SSH_ENDED, s_publish_manifest, s_publish_len, NULL);
    CHECK(!trial_check());
    CHECK(shown("It can.") && !strcmp(s_commands[1], WAY2_MANIFEST));
}

// Three times in a row the right server says this version's check fails.
static void broken_three_times(ssh_result_t r, const void *data, size_t len, int line)
{
    start_trial();
    for (int i = 0; i < 3; i++)
        reply(r, data, len, NULL);
    const int64_t t0 = stub_now_us;
    check("went back", trial_check(), line);
    check("three tries", s_fetches == 3, line);
    check("waited 10 and 20 s", stub_now_us - t0 >= 30000000, line);
    check("said so",
          shown(C_ERR "It can't." C_0 " Going back to the version before, restarting...\n") &&
              shown("Trying again in 10 s.") && shown("Trying again in 20 s."),
          line);
    check("went back once", s_backs == 1 && s_valid_calls == 0 && s_restarts == 0, line);
    check("asked nothing", s_asked == 0 && !s_questions_at[0] && !s_questions_at[2], line);
}
static void t_signature_refused(void)
{
    broken_three_times(SSH_SIGNATURE_REFUSED, "", 0, __LINE__);
}
static void t_not_genuine(void)
{
    static char forged[MANIFEST2_MAX];
    const size_t n =
        manifest_for(forged, sizeof(forged), NEWER, s_image_len, s_image_hash, NOTE, s_forger_sk);
    broken_three_times(SSH_ENDED, forged, n, __LINE__);
    CHECK(times_shown(C_ERR "What came is not the signed update information." C_0 "\n") == 3);
}
static void t_junk_on_trial(void)
{
    broken_three_times(SSH_ENDED, "\x1b]0;owned\x07\x1b[6n", 14, __LINE__);
    CHECK(!shown("owned"));
}

// Anything less than three times "broken" leaves the old rule: ten good seconds.
static void unsure(const ssh_result_t *r, int n, int fetches, int line)
{
    start_trial();
    for (int i = 0; i < n; i++)
        reply(r[i], "", 0, NULL);
    check("no going back", !trial_check() && s_backs == 0, line);
    check("tries", s_fetches == fetches, line);
    check("could not",
          shown("Could not try it out. It stays once Wi-Fi and the tunnel have worked for ten "
                "seconds.\n"),
          line);
    check("kept after ten good seconds", run_task(60) == TASK_ENDED && s_valid_calls == 1, line);
    check("questions on again", s_questions, line);
}
static void t_lost_at_the_end(void)
{
    const ssh_result_t r[] = {SSH_SIGNATURE_REFUSED, SSH_SIGNATURE_REFUSED, SSH_LOST};
    unsure(r, 3, 3, __LINE__);
}
static void t_lost_at_the_start(void)
{
    const ssh_result_t r[] = {SSH_LOST, SSH_SIGNATURE_REFUSED, SSH_SIGNATURE_REFUSED};
    unsure(r, 3, 3, __LINE__);
}
static void t_unreachable(void)
{
    const ssh_result_t r[] = {SSH_UNREACHABLE, SSH_UNREACHABLE, SSH_UNREACHABLE};
    unsure(r, 3, 3, __LINE__);
}
static void t_refused(void)
{
    // It would ask, or doesn't know our key: no conclusion, and no more tries
    const ssh_result_t r[] = {SSH_REFUSED};
    unsure(r, 1, 1, __LINE__);
}
static void t_no_files(void)
{
    // Neither manifest2 nor the old manifest, both ways each, one attempt
    const ssh_result_t r[] = {SSH_FAILED, SSH_FAILED, SSH_FAILED, SSH_FAILED};
    unsure(r, 4, 4, __LINE__);
    CHECK(!strcmp(s_commands[0], WAY1_MANIFEST) && !strcmp(s_commands[1], WAY2_MANIFEST));
    CHECK(!strcmp(s_commands[2], WAY1_OLD) && !strcmp(s_commands[3], WAY2_OLD));
}

// One attempt at a server that has the old manifest but no manifest2: a
// restricted one, whose `case` for our key knows only the old names (first), or
// an account with files from before the second signature.
static void only_old(bool restricted)
{
    const ssh_result_t no = restricted ? SSH_ENDED : SSH_FAILED;
    reply(no, "", 0, NULL);
    reply(no, "", 0, NULL);
    if (!restricted) reply(SSH_FAILED, "", 0, NULL);
    reply(SSH_ENDED, s_publish_old, s_publish_old_len, NULL);
}
static void goes_back_without_manifest2(bool restricted, int line)
{
    start_trial();
    for (int i = 0; i < 3; i++)
        only_old(restricted);
    check("went back", trial_check() && s_backs == 1 && s_valid_calls == 0, line);
    check("three tries", s_fetches == (restricted ? 9 : 12), line);
    check("said why",
          shown(C_ERR "It can't: the server has no manifest2." C_0
                      " Going back to the version before, restarting...\n"),
          line);
    check("asked nothing", s_asked == 0 && s_begins == 0, line);
}
static void t_only_old_manifest(void)
{
    goes_back_without_manifest2(false, __LINE__);
}
static void t_only_old_manifest_restricted(void)
{
    goes_back_without_manifest2(true, __LINE__);
}
// The old manifest is not genuine: maybe not the right server, so no conclusion
static void t_old_manifest_forged(void)
{
    static char forged[MANIFEST2_MAX];
    const size_t n =
        manifest_for(forged, sizeof(forged), NEWER, s_image_len, s_image_hash, NOTE, s_forger_sk);
    start_trial();
    reply(SSH_FAILED, "", 0, NULL);
    reply(SSH_FAILED, "", 0, NULL);
    reply(SSH_ENDED, forged, n - MLDSA65_SIG_LEN, NULL);
    CHECK(!trial_check());
    CHECK(s_fetches == 3 && s_backs == 0 && shown("Could not try it out."));
    CHECK(run_task(60) == TASK_ENDED && s_valid_calls == 1);
}
// The server gets manifest2 between two tries (or the owner is just publishing)
static void t_manifest2_comes(void)
{
    start_trial();
    only_old(false);
    reply(SSH_ENDED, s_publish_manifest, s_publish_len, NULL);
    CHECK(!trial_check());
    CHECK(shown("It can.") && s_backs == 0 && !shown("no manifest2"));
}
// The last try fails in another way: then that is not the reason it gives
static void t_only_old_then_refused(void)
{
    start_trial();
    only_old(false);
    only_old(false);
    reply(SSH_SIGNATURE_REFUSED, "", 0, NULL);
    CHECK(trial_check());
    CHECK(s_backs == 1 && shown("It can't." C_0 " Going back") && !shown("no manifest2"));
}
// The connection breaks off while it asks for the old one: the network's doing
static void t_old_manifest_lost(void)
{
    start_trial();
    for (int i = 0; i < 3; i++) {
        reply(SSH_FAILED, "", 0, NULL);
        reply(SSH_FAILED, "", 0, NULL);
        reply(SSH_LOST, "", 0, NULL);
    }
    CHECK(!trial_check());
    CHECK(s_fetches == 9 && s_backs == 0 && shown("Could not try it out."));
}

static void t_broken_then_works(void)
{
    start_trial();
    reply(SSH_SIGNATURE_REFUSED, "", 0, NULL);
    reply(SSH_ENDED, s_publish_manifest, s_publish_len, NULL);
    CHECK(!trial_check());
    CHECK(shown("It can.") && s_fetches == 2 && s_backs == 0);
}

// Wi-Fi goes away after the first try: a try without a route proves nothing.
static void wifi_gone(void)
{
    s_net = NET_IDLE;
}
static void t_route_gone(void)
{
    start_trial();
    reply(SSH_SIGNATURE_REFUSED, "", 0, wifi_gone);
    reply(SSH_SIGNATURE_REFUSED, "", 0, NULL);
    reply(SSH_SIGNATURE_REFUSED, "", 0, NULL);
    CHECK(!trial_check());
    CHECK(s_fetches == 1 && s_backs == 0 && shown("Could not try it out."));
}

static void t_no_key_yet(void)
{
    start_trial();
    s_vault = VAULT_LOCKED; // it needs our key: wait for the passphrase
    CHECK(!trial_check());
    CHECK(s_fetches == 0 && s_out_len == 0);
    CHECK(run_task(60) == TASK_RUNS && s_valid_calls == 0); // and not good seconds either
    s_vault = VAULT_OPEN;
    reply(SSH_ENDED, s_publish_manifest, s_publish_len, NULL);
    CHECK(!trial_check());
    CHECK(shown("It can."));
}

static void t_no_update_host(void)
{
    start_trial();
    s_update_host[0] = '\0';
    CHECK(!trial_check());
    CHECK(s_fetches == 0 && s_out_len == 0);
    CHECK(s_questions);
    CHECK(run_task(60) == TASK_ENDED && s_valid_calls == 1); // ten good seconds then
}
static void t_host_unparsable(void)
{
    start_trial();
    s_parse_ok = false;
    CHECK(!trial_check());
    CHECK(s_fetches == 0 && run_task(60) == TASK_ENDED);
}
static void t_auto_host(void)
{
    start_trial();
    s_update_host[0] = '\0';
    snprintf(s_auto_host, sizeof(s_auto_host), "home");
    reply(SSH_ENDED, s_publish_manifest, s_publish_len, NULL);
    CHECK(!trial_check());
    CHECK(shown("fetch updates from home?") && !strcmp(s_fetched_from.label, "home"));
}

// At the start, Wi-Fi comes up after a while: the check waits for it, once.
static void t_waits_for_wifi(void)
{
    start_trial();
    s_net = NET_JOINING;
    s_net_up_at_us = 20000000;
    reply(SSH_ENDED, s_publish_manifest, s_publish_len, NULL);
    CHECK(!trial_check());
    CHECK(shown(C_DIM "Waiting for the network, to try out this new version. Any key: later." C_0
                      "\n"));
    CHECK(stub_now_us >= 20000000 && stub_now_us < 21000000 && shown("It can."));
}
static void t_wifi_never_comes(void)
{
    start_trial();
    s_net = NET_JOINING;
    CHECK(!trial_check());
    CHECK(s_fetches == 0 && stub_now_us >= 89000000 && stub_now_us <= 90000000);
    CHECK(run_task(30) == TASK_RUNS && s_valid_calls == 0); // undecided
    const int waits = s_key_waits;
    CHECK(!trial_check());
    CHECK(s_key_waits == waits && times_shown("Waiting for the network") == 1); // only once
    s_net = NET_UP;
    reply(SSH_ENDED, s_publish_manifest, s_publish_len, NULL);
    CHECK(!trial_check());
    CHECK(shown("It can."));
}
static void t_key_ends_the_wait(void)
{
    start_trial();
    s_net = NET_JOINING;
    s_key_after = 3;
    CHECK(!trial_check());
    CHECK(s_key_waits == 3 && s_fetches == 0);
}

// The update host is reached through the tunnel, which is not up.
static void t_tunnel_down(void)
{
    start_trial();
    s_through_tunnel = true;
    s_vpn = VPN_WAITING;
    CHECK(!trial_check());
    CHECK(s_fetches == 0 && shown("Waiting for the network"));
    s_vpn = VPN_UP;
    reply(SSH_ENDED, s_publish_manifest, s_publish_len, NULL);
    CHECK(!trial_check());
    CHECK(shown("It can."));
}

// The check hangs: nothing moves in ssh.c for a minute, and the trial's task
// sends the version back.
static int s_hang_s;
static void hang(void)
{
    if (run_task(s_hang_s) == TASK_WENT_BACK) RESTARTED(); // the Tab5 restarts
}
// A slow network, or someone on it who holds each answer back for almost as
// long as ssh.c waits for it (30 s at most): every so many seconds a step
// gets through.
static int s_step_s, s_steps_until_s;
static void step_now_and_then(int64_t now_s)
{
    if (now_s % s_step_s == 0 && now_s <= s_steps_until_s) s_progress++;
}
static void t_check_hangs(void)
{
    start_trial();
    s_hang_s = 400;
    reply(SSH_ENDED, s_publish_manifest, 10, hang);
    const int64_t t0 = stub_now_us;
    CHECK(trial_check());
    CHECK(s_backs == 1 && s_valid_calls == 0);
    CHECK(stub_now_us - t0 > 60000000 && stub_now_us - t0 < 63000000);
}
// Slow, but it gets on: ten minutes are no hang. A limit on the whole attempt
// would let the network send every new version back.
static void t_check_slow(void)
{
    start_trial();
    s_hang_s = 600;
    s_step_s = 29;
    s_steps_until_s = 1000;
    s_each_second = step_now_and_then;
    reply(SSH_ENDED, s_publish_manifest, s_publish_len, hang);
    CHECK(!trial_check());
    CHECK(s_backs == 0 && shown("It can."));
    CHECK(run_task(60) == TASK_ENDED && s_valid_calls == 1);
}
// It got on for over three minutes, then nothing more came: that one hangs.
static void t_check_slow_then_hangs(void)
{
    start_trial();
    s_hang_s = 400;
    s_step_s = 20;
    s_steps_until_s = 200;
    s_each_second = step_now_and_then;
    reply(SSH_ENDED, s_publish_manifest, 10, hang);
    CHECK(trial_check());
    CHECK(s_backs == 1 && s_valid_calls == 0);
    CHECK(stub_now_us > 260000000 && stub_now_us < 263000000);
}
// Three slow tries in a row, each still for a while and with a pause between
// them: the clock starts again with each try, so none hangs.
static void t_three_slow_tries(void)
{
    start_trial();
    s_hang_s = 50;
    for (int i = 0; i < 3; i++)
        s_replies[s_nreplies++] = (reply_t){.r = SSH_LOST, .meanwhile = hang};
    CHECK(!trial_check());
    CHECK(s_backs == 0 && s_fetches == 3 && shown("Could not try it out."));
}
// And slow ones that keep getting on: three of six minutes each.
static void t_three_long_tries(void)
{
    start_trial();
    s_hang_s = 360;
    s_step_s = 25;
    s_steps_until_s = 10000;
    s_each_second = step_now_and_then;
    for (int i = 0; i < 3; i++)
        s_replies[s_nreplies++] = (reply_t){.r = SSH_LOST, .meanwhile = hang};
    CHECK(!trial_check());
    CHECK(s_backs == 0 && s_fetches == 3 && shown("Could not try it out."));
}

// A good second: the console runs, the keys are open, Wi-Fi and the tunnel are
// up. One bad second starts the ten again.
static int s_bad_second;
static void (*s_spoil)(void);
static void spoil_at(int64_t now_s)
{
    if (now_s == s_bad_second && s_spoil) s_spoil();
    if (now_s == s_bad_second + 1) { // and good again
        s_shell_running = true;
        s_vault = VAULT_OFF;
        s_net = NET_UP;
        s_vpn = VPN_NONE;
    }
}
static void no_shell(void)
{
    s_shell_running = false;
}
static void locked(void)
{
    s_vault = VAULT_LOCKED;
}
static void no_wifi(void)
{
    s_net = NET_JOINING;
}
static void tunnel_waits(void)
{
    s_vpn = VPN_WAITING;
}
static void tunnel_failed(void)
{
    s_vpn = VPN_FAILED;
}
static void tunnel_locked(void)
{
    s_vpn = VPN_LOCKED;
}
static void tunnel_up(void)
{
    s_vpn = VPN_UP;
}

static void t_good_seconds(void)
{
    void (*spoilers[])(void) = {no_shell,     locked,        no_wifi,
                                tunnel_waits, tunnel_failed, tunnel_locked};
    static const char *const names[] = {"no shell",     "locked",        "no Wi-Fi",
                                        "tunnel waits", "tunnel failed", "tunnel locked"};
    for (size_t i = 0; i < sizeof(spoilers) / sizeof(spoilers[0]); i++) {
        if (fork() == 0) { // a fresh update.c for each
            s_failed = 0;
            start_trial();
            s_update_host[0] = '\0'; // no check possible: good seconds decide
            CHECK(!trial_check());
            s_spoil = spoilers[i];
            s_bad_second = 5;
            s_each_second = spoil_at;
            const int64_t t0 = stub_now_us;
            CHECK(run_task(60) == TASK_ENDED);
            check(names[i], s_task_ended_us - t0 >= 15000000, __LINE__); // ten more good seconds
            exit(s_failed != 0);
        }
        int status;
        wait(&status);
        check(names[i], WIFEXITED(status) && WEXITSTATUS(status) == 0, __LINE__);
    }
    // The tunnel up counts as good as no tunnel.
    start_trial();
    s_update_host[0] = '\0';
    CHECK(!trial_check());
    s_spoil = tunnel_up;
    s_bad_second = 1;
    s_each_second = spoil_at;
    const int64_t t0 = stub_now_us;
    CHECK(run_task(60) == TASK_ENDED && s_task_ended_us - t0 <= 11000000);
}

static void t_keep_by_hand(void)
{
    start_trial();
    s_valid_err = ESP_ERR_INVALID_STATE;
    CHECK(!update("keep"));
    CHECK(shown(C_ERR "That failed." C_0 "\n") && update_on_trial());
    s_valid_err = ESP_OK;
    CHECK(!update("keep"));
    CHECK(shown("Keeping this version.\n") && !update_on_trial() && s_valid_calls == 2);
    CHECK(run_task(60) == TASK_ENDED && s_valid_calls == 2); // the task sees it is over
    CHECK(!trial_check() && s_fetches == 0);
}

// Going back fails (otadata can't be written): it stays undecided, so the next
// restart goes back, and nothing keeps it in the meantime.
static void t_going_back_fails(void)
{
    start_trial();
    s_back_err = ESP_FAIL;
    for (int i = 0; i < 3; i++)
        reply(SSH_SIGNATURE_REFUSED, "", 0, NULL);
    CHECK(!trial_check());
    CHECK(s_backs == 1 && shown(C_ERR "That failed." C_0 " The next restart goes back.\n"));
    CHECK(run_task(120) == TASK_RUNS && s_valid_calls == 0);
    CHECK(!trial_check() && s_fetches == 3);
    CHECK(update_on_trial());
}

// The trial's task found the check hanging and could not go back. When the
// check then comes back after all, it must not keep the version.
static void t_hang_then_cant_go_back(void)
{
    start_trial();
    s_back_err = ESP_FAIL;
    s_hang_s = 200;
    reply(SSH_ENDED, s_publish_manifest, s_publish_len, hang);
    CHECK(!trial_check());
    CHECK(s_backs == 1 && !shown("It can."));
    CHECK(shown(C_ERR "The check hung." C_0 " The next restart goes back.\n"));
    CHECK(run_task(120) == TASK_RUNS && s_valid_calls == 0);
    CHECK(!trial_check() && s_fetches == 1 && update_on_trial());
}

/* ---- The tests: built without a key ---------------------------------------------- */
static void t_nokey_update(void)
{
    offer_new();
    CHECK(!update(""));
    CHECK(shown("Updates are off: it was built without signing keys (see docs/updates.md).\n"));
    CHECK(s_fetches == 0);
    CHECK(update_signatures() == NULL); // for `info`
    NOTHING_BOOTABLE();
    // Nothing to lose here: no warning about the version before
    CHECK(update("back") && !shown("both signatures"));
    extern const uint8_t app_notes[];
    CHECK(!memcmp(app_notes, "telpher-app\0\0\0\0\0", 16));
}
static void t_nokey_trial(void)
{
    start_trial();
    reply(SSH_ENDED, s_publish_manifest, s_publish_len, NULL);
    CHECK(!trial_check());
    CHECK(s_fetches == 0 && run_task(60) == TASK_ENDED && s_valid_calls == 1);
}

/* ---- Running them ------------------------------------------------------------- */
static int run(const char *name, void (*test)(void))
{
    fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
        s_test = name;
        reset();
        test();
        CHECK(screen_harmless());
        CHECK(s_misuse == 0);          // the OTA functions were called as ESP-IDF allows
        CHECK(s_asked_while_off == 0); // and nobody was asked while nobody watches
        exit(s_failed != 0);
    }
    int status;
    waitpid(pid, &status, 0);
    const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    printf("%s %s\n", ok ? "ok  " : "FAIL", name);
    return !ok;
}
#define RUN(t) failed += run(#t + 2, t)

int main(int argc, char **argv)
{
    if (argc < 2 || sodium_init() < 0) return 2;
    uint8_t seed[32], pk[32], forger_pk[32];
    static uint8_t pk_pq[MLDSA65_KEY_LEN], forger_pk_pq[MLDSA65_KEY_LEN];
    if (load(argv[1], "seed", seed, sizeof(seed)) != 32) return 2;
    crypto_sign_seed_keypair(pk, s_sk, seed);
    crypto_sign_keypair(forger_pk, s_forger_sk);
    if (load(argv[1], "seed-pq", seed, sizeof(seed)) != 32) return 2;
    signer_keys(pk_pq, s_sk_pq, seed);
    randombytes_buf(seed, sizeof(seed));
    signer_keys(forger_pk_pq, s_forger_sk_pq, seed);
    if (memcmp(pk, UPDATE_KEY, 32) || memcmp(pk_pq, UPDATE_KEY_PQ, sizeof(pk_pq))) {
        printf("update_key.h or update_key_pq.h is not the throw-away key of this test\n");
        return 2;
    }
    s_image_len = load(argv[1], "new.img", s_image, sizeof(s_image));
    crypto_hash_sha256(s_image_hash, s_image, s_image_len);
    s_publish_len = load(argv[1], "new.man2", s_publish_manifest, sizeof(s_publish_manifest));
    s_publish_old_len = load(argv[1], "new.man", s_publish_old, sizeof(s_publish_old));
    if (s_image_len < 20000 || s_image_len == sizeof(s_image) ||
        memcmp(s_image, "IMG " NEW "\n", 20))
        return 2;

    int failed = 0;
    if (argc > 2 && !strcmp(argv[2], "nokey")) {
        RUN(t_nokey_update);
        RUN(t_nokey_trial);
        printf(failed ? "%d test(s) of update.c without keys failed\n"
                      : "update.c without keys: all tests passed\n",
               failed);
        return failed != 0;
    }
    RUN(t_signer_is_publish);
    RUN(t_installs_a_genuine_update);
    RUN(t_second_way);
    RUN(t_first_way_partial);
    RUN(t_no_manifest);
    RUN(t_manifest_too_long);
    RUN(t_not_signed);
    RUN(t_not_newer);
    RUN(t_hostile_text);
    RUN(t_asks_first);
    RUN(t_tried_before);
    RUN(t_no_room);
    RUN(t_cant_begin);
    RUN(t_short_image);
    RUN(t_empty_image);
    RUN(t_long_image);
    RUN(t_image_breaks_off);
    RUN(t_image_ctrl_c);
    RUN(t_image_not_there);
    RUN(t_wrong_hash);
    RUN(t_wrong_size);
    RUN(t_write_fails);
    RUN(t_end_refuses);
    RUN(t_no_description);
    RUN(t_boot_refuses);
    RUN(t_version_differs);
    RUN(t_one_byte);
    RUN(t_where_from);
    RUN(t_update_from);
    RUN(t_usage);
    RUN(t_back);
    RUN(t_back_with_psk);
    RUN(t_back_to_one_signature);
    RUN(t_not_a_trial);
    RUN(t_trial_starts);
    RUN(t_proved);
    RUN(t_proved_by_older);
    RUN(t_trial_second_way);
    RUN(t_signature_refused);
    RUN(t_not_genuine);
    RUN(t_junk_on_trial);
    RUN(t_lost_at_the_end);
    RUN(t_lost_at_the_start);
    RUN(t_unreachable);
    RUN(t_refused);
    RUN(t_no_files);
    RUN(t_only_old_manifest);
    RUN(t_only_old_manifest_restricted);
    RUN(t_old_manifest_forged);
    RUN(t_manifest2_comes);
    RUN(t_only_old_then_refused);
    RUN(t_old_manifest_lost);
    RUN(t_broken_then_works);
    RUN(t_route_gone);
    RUN(t_no_key_yet);
    RUN(t_no_update_host);
    RUN(t_host_unparsable);
    RUN(t_auto_host);
    RUN(t_waits_for_wifi);
    RUN(t_wifi_never_comes);
    RUN(t_key_ends_the_wait);
    RUN(t_tunnel_down);
    RUN(t_check_hangs);
    RUN(t_check_slow);
    RUN(t_check_slow_then_hangs);
    RUN(t_three_slow_tries);
    RUN(t_three_long_tries);
    RUN(t_good_seconds);
    RUN(t_keep_by_hand);
    RUN(t_going_back_fails);
    RUN(t_hang_then_cant_go_back);
    printf(failed ? "%d test(s) of update.c failed\n" : "update.c: all tests passed\n", failed);
    return failed != 0;
}
