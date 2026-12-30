/*
 * PC test of where the modules meet: the real keyboard.c, shell.c, ssh.c and
 * term.c (with keymap.c, usbkeys.c, clock_rule.c and libvterm) linked together
 * and run as tasks, the way the Tab5 runs them. Run by test/run.sh (unit mode).
 *
 * Why: each *_unit.c and shell_test.c fakes the rest of the app, so a bug where
 * two modules meet can't show there. One did: the lock wipes the key queue by
 * filling it with blank events (keyboard.c, scrub()). The shell, waiting in
 * keys_get() at a higher priority than the lock task, woke on the first blank
 * and took it for a key press, so `auto` stopped reconnecting when the Tab5
 * locked itself, and a session lost its "needs you" mark.
 *
 * How: each FreeRTOS task (the shell, the lock task, the USB typing task) is a
 * thread, but only one runs at a time, and a small scheduler here decides which,
 * as FreeRTOS does on one core: the highest priority that is ready runs; a task
 * that sends to a queue a higher-priority task waits on lets that task run at
 * once, before the send returns; equal priorities don't push each other aside.
 * Time is the stubs' clock (test/stubs), and moves only when every task waits:
 * then to the next moment one of them wakes. So a minute of waiting takes no
 * time, and every run comes out the same. --wrap puts this scheduler under
 * xQueueSend(), xQueueReceive(), vTaskDelay() and xTaskCreate(); the stubs'
 * own queues keep the items. (stub_on_wait could run the lock task while the
 * shell waits, but only to its end: the shell would then find the queue
 * already wiped, and the bug above, which needs the shell to run in the middle
 * of the wipe, would not show.)
 *
 * Each case's comment says what fails if the code before that fix (keyboard.c
 * from commit 5cd9ac4) is linked instead: cases 1 and 2. Cases 3 and 4 pass
 * there too; they guard the same seams against other mistakes.
 *
 * Keys are typed over the USB cable (a script of bytes at given times), through
 * the real usbkeys.c and keyboard.c. The I2C keyboard is not there. The server
 * is a fake libssh (test/stubs/libssh/libssh.h): it takes the connection,
 * shows a key that is pinned, lets us in without a password, and then sends
 * a script of text at given times, or breaks off; what the session sends it
 * is kept. The TCP connection is a real one, to a socket on 127.0.0.1 that
 * this test opens and nobody reads.
 *
 * What is faked, and so not tested here: the screen (screen.c: the test asks
 * term_attention() itself, as the drawing task would, and screen_cover() only
 * remembers what the lock screen shows), the vault (one passphrase, no
 * Argon2), Wi-Fi, the tunnel, settings in flash, updates, ping. Both cores of
 * the ESP32-P4 are one here: what can only go wrong when two tasks run at the
 * same moment can't show.
 *
 * Each case runs in a process of its own (fork): the modules keep their state
 * in static variables, and the tasks never end.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/usb_serial_jtag.h"
#include "libssh/libssh.h"
#include "ping.h"
#include "stubs.h"
#include "update.h"
#include "vault.h"
#include "vpn.h"

#define PASS "correct horse battery" // the fake vault's passphrase
// The server's key, as `host pin` takes it: SHA256: and 43 characters
#define SERVER_FP "SHA256:abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQ"
#define FOREVER   INT64_MAX
#define S(sec)    ((int64_t)((sec) * 1000000.0)) // seconds on the stubs' clock (microseconds)

/* ---- The scheduler ------------------------------------------------------------ */
// The task that runs holds s_m; the others wait for their turn.
typedef struct task {
    const char *name;
    int prio;
    TaskFunction_t fn;
    pthread_t thread;
    pthread_cond_t turn;
    bool ready;       // may run, or runs
    uint64_t since;   // when it became ready: equal priorities go in that order
    int64_t wake_us;  // waiting: when the wait ends
    QueueHandle_t on; // waiting for an item from this queue
} task_t;

#define MAX_TASKS 8
static task_t s_tasks[MAX_TASKS];
static int s_ntasks;
static pthread_mutex_t s_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_over_cv = PTHREAD_COND_INITIALIZER;
static bool s_over;
static task_t *s_cur;
static __thread task_t *s_self;
static uint64_t s_seq;
static int64_t s_end_us; // the case ends when the clock would pass this

// Things the test looks at, at a given moment (as a person would look at the
// screen). They run between two tasks, with the clock at that moment.
typedef struct {
    int64_t at;
    void (*fn)(void);
} probe_t;
static probe_t s_probes[16];
static int s_nprobes, s_next_probe;

static void at(double sec, void (*fn)(void))
{
    s_probes[s_nprobes++] = (probe_t){S(sec), fn};
}

static void make_ready(task_t *t)
{
    t->ready = true;
    t->since = ++s_seq;
    t->on = NULL;
}

static task_t *pick(void)
{
    task_t *best = NULL;
    for (int i = 0; i < s_ntasks; i++) {
        task_t *t = &s_tasks[i];
        if (t->ready &&
            (!best || t->prio > best->prio || (t->prio == best->prio && t->since < best->since)))
            best = t;
    }
    return best;
}

// The end of the case: the test's main thread looks at the result, and no task runs again.
static void over(void)
{
    s_over = true;
    s_cur = NULL;
    pthread_cond_signal(&s_over_cv);
    for (;;)
        pthread_cond_wait(&s_self->turn, &s_m);
}

// The running task has set its own state (waiting, or still ready): let the
// right one run, and come back when it is this one's turn again.
static void schedule(void)
{
    task_t *next;
    while (!(next = pick())) { // all wait: the clock moves on to whatever comes first
        int64_t when = s_next_probe < s_nprobes ? s_probes[s_next_probe].at : FOREVER;
        for (int i = 0; i < s_ntasks; i++)
            if (!s_tasks[i].ready && s_tasks[i].wake_us < when) when = s_tasks[i].wake_us;
        if (when == FOREVER || when > s_end_us) over();
        if (when > stub_now_us) stub_now_us = when;
        while (s_next_probe < s_nprobes && s_probes[s_next_probe].at <= stub_now_us)
            s_probes[s_next_probe++].fn();
        for (int i = 0; i < s_ntasks; i++)
            if (!s_tasks[i].ready && s_tasks[i].wake_us <= stub_now_us) make_ready(&s_tasks[i]);
    }
    s_cur = next;
    if (next == s_self) return;
    pthread_cond_signal(&next->turn);
    while (s_cur != s_self)
        pthread_cond_wait(&s_self->turn, &s_m);
}

// Wait until the clock reaches `until`, or an item comes into q (NULL: only the clock).
static void block(QueueHandle_t q, int64_t until)
{
    s_self->ready = false;
    s_self->on = q;
    s_self->wake_us = until;
    schedule();
}

static void *task_main(void *arg)
{
    task_t *t = arg;
    s_self = t;
    pthread_mutex_lock(&s_m);
    while (s_cur != t)
        pthread_cond_wait(&t->turn, &s_m);
    t->fn(NULL);
    fprintf(stderr, "task %s returned\n", t->name); // FreeRTOS tasks never do
    abort();
}

static void task_new(TaskFunction_t fn, const char *name, int prio)
{
    if (s_ntasks == MAX_TASKS) abort();
    task_t *t = &s_tasks[s_ntasks++];
    *t = (task_t){.name = name, .prio = prio, .fn = fn};
    pthread_cond_init(&t->turn, NULL);
    make_ready(t);
    pthread_create(&t->thread, NULL, task_main, t);
    // FreeRTOS lets a new task of higher priority run at once
    if (s_self && prio > s_self->prio) {
        s_self->since = ++s_seq;
        schedule();
    }
}

BaseType_t __real_xQueueSend(QueueHandle_t q, const void *item, TickType_t ticks);
BaseType_t __real_xQueueReceive(QueueHandle_t q, void *item, TickType_t ticks);

static int s_blank_wakes; // a task waiting for a key was woken by a blank of a scrub

BaseType_t __wrap_xQueueSend(QueueHandle_t q, const void *item, TickType_t ticks)
{
    const BaseType_t sent = __real_xQueueSend(q, item, ticks);
    if (!sent) return sent;
    for (int i = 0; i < s_ntasks; i++) {
        task_t *t = &s_tasks[i];
        if (t->ready || t->on != q) continue;
        if (((const key_event_t *)item)->code == KEY_NONE) s_blank_wakes++;
        make_ready(t);
        if (s_self && t->prio > s_self->prio) { // it runs now, before this send returns
            s_self->since = ++s_seq;
            schedule();
        }
        break;
    }
    return sent;
}

BaseType_t __wrap_xQueueReceive(QueueHandle_t q, void *item, TickType_t ticks)
{
    const int64_t until = ticks == portMAX_DELAY ? FOREVER : stub_now_us + ticks * 1000LL;
    for (;;) {
        if (q->count) return __real_xQueueReceive(q, item, 0);
        if (stub_now_us >= until) return pdFALSE;
        block(q, until); // woken by an item, another task may still take it first: look again
    }
}

void __wrap_vTaskDelay(TickType_t ticks)
{
    if (!ticks) {
        s_self->since = ++s_seq;
        schedule();
        return;
    }
    block(NULL, stub_now_us + ticks * 1000LL);
}

BaseType_t __wrap_xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                              UBaseType_t prio, TaskHandle_t *handle)
{
    if (handle) *handle = NULL;
    task_new(fn, name, prio);
    return pdPASS;
}

// ssh.c measures its timeouts with CLOCK_MONOTONIC: give it the stubs' clock
int __real_clock_gettime(clockid_t id, struct timespec *t);
int __wrap_clock_gettime(clockid_t id, struct timespec *t)
{
    if (id != CLOCK_MONOTONIC) return __real_clock_gettime(id, t);
    *t =
        (struct timespec){.tv_sec = stub_now_us / 1000000, .tv_nsec = stub_now_us % 1000000 * 1000};
    return 0;
}

/* ---- Typing over the USB cable --------------------------------------------------- */
typedef struct {
    int64_t at;
    const char *bytes;
} typed_t;
static typed_t s_typed[16];
static int s_ntyped, s_next_typed;
static size_t s_typed_pos;

static void type(double sec, const char *bytes)
{
    s_typed[s_ntyped++] = (typed_t){S(sec), bytes};
}

esp_err_t usb_serial_jtag_driver_install(usb_serial_jtag_driver_config_t *config)
{
    return ESP_OK;
}

int usb_serial_jtag_read_bytes(void *buf, uint32_t length, uint32_t ticks)
{
    const int64_t until = ticks == portMAX_DELAY ? FOREVER : stub_now_us + ticks * 1000LL;
    for (;;) {
        if (s_next_typed < s_ntyped && s_typed[s_next_typed].at <= stub_now_us) {
            const char *p = s_typed[s_next_typed].bytes + s_typed_pos;
            size_t n = strlen(p);
            if (n > length) n = length;
            memcpy(buf, p, n);
            s_typed_pos += n;
            if (!s_typed[s_next_typed].bytes[s_typed_pos]) s_next_typed++, s_typed_pos = 0;
            return n;
        }
        if (stub_now_us >= until) return 0;
        const int64_t next = s_next_typed < s_ntyped ? s_typed[s_next_typed].at : FOREVER;
        block(NULL, next < until ? next : until);
    }
}

// No Tab5 Keyboard: the I2C bus doesn't open, so keyboard.c starts only the USB task.
esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *config, i2c_master_bus_handle_t *bus)
{
    return ESP_FAIL;
}
esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *config,
                                    i2c_master_dev_handle_t *dev)
{
    return ESP_FAIL;
}
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t dev, const uint8_t *data, size_t n,
                              int timeout_ms)
{
    return ESP_FAIL;
}
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t dev, const uint8_t *data, size_t n,
                                      uint8_t *in, size_t in_n, int timeout_ms)
{
    return ESP_FAIL;
}
esp_err_t gpio_config(const gpio_config_t *config)
{
    return ESP_OK;
}
int gpio_get_level(gpio_num_t gpio)
{
    return 1;
}

/* ---- What the console shows ---------------------------------------------------------- */
// Everything shell.c and ssh.c write into the terminal, in order, also what the
// server sends. The terminal itself (term.c) is the real one.
static char s_console[1 << 20];
static size_t s_console_len;

void __real_term_write(const char *data, size_t len);
void __wrap_term_write(const char *data, size_t len)
{
    const size_t n =
        len < sizeof(s_console) - 1 - s_console_len ? len : sizeof(s_console) - 1 - s_console_len;
    memcpy(s_console + s_console_len, data, n);
    s_console_len += n;
    s_console[s_console_len] = '\0';
    __real_term_write(data, len);
}

static bool saw(const char *text)
{
    return strstr(s_console, text) != NULL;
}

/* ---- The screen (screen.c) ------------------------------------------------------------ */
static bool s_covered; // the lock screen hides the console
static int s_lock_screens;
static char s_cover[256];

// voice.c: no microphone here, and no session goes to a voice host
// (push-to-talk is tested in test/ssh.sh and test/host_test.c)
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
voice_mark_t voice_mark(void)
{
    return VOICE_OFF;
}
bool voice_host_is(const ssh_target_t *t)
{
    return false;
}

void screen_cover(const char *text)
{
    if (text && !s_covered) s_lock_screens++;
    s_covered = text != NULL;
    snprintf(s_cover, sizeof(s_cover), "%s", text ? text : "");
}
bool screen_font_step(int step, bool *saved)
{
    if (saved) *saved = true;
    return true;
}
int screen_brightness(int delta)
{
    return 50;
}
bool screen_flip(void)
{
    return true;
}
const char *screen_font_name(void)
{
    return "medium";
}
void status_left(const char *text)
{
}
void screen_status_text(char *out, size_t n)
{
    snprintf(out, n, "[]");
}

/* ---- Settings (board.c) --------------------------------------------------------------- */
typedef struct {
    char ns[16], key[16], value[200];
} setting_t;
static setting_t s_set[32];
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
    const setting_t *s = find(ns, key);
    if (!s || strlen(s->value) + 1 > cap) return false;
    memcpy(out, s->value, strlen(s->value) + 1);
    return true;
}
bool setting_set(const char *ns, const char *key, const char *value)
{
    setting_t *s = find(ns, key);
    if (!value) {
        if (s) *s = s_set[--s_nset];
        return true;
    }
    if (strlen(ns) > 15 || strlen(key) > 15 || strlen(value) >= sizeof(s->value)) return false;
    if (!s) {
        if (s_nset == 32) return false;
        s = &s_set[s_nset++];
        snprintf(s->ns, sizeof(s->ns), "%s", ns);
        snprintf(s->key, sizeof(s->key), "%s", key);
    }
    snprintf(s->value, sizeof(s->value), "%s", value);
    return true;
}
const char *setting_not_saved(void)
{
    return "not saved";
}
bool setting_room(int *used, int *total)
{
    return false;
}
bool setting_clear(const char *ns)
{
    for (int i = s_nset - 1; i >= 0; i--)
        if (!strcmp(s_set[i].ns, ns)) setting_set(ns, s_set[i].key, NULL);
    return true;
}
void setting_each(const char *ns, void (*fn)(const char *key, const char *value))
{
    for (int i = 0; i < s_nset; i++)
        if (!strcmp(s_set[i].ns, ns)) fn(s_set[i].key, s_set[i].value);
}

/* ---- board.c, update.c, ping.c, wifi_ui.c, net.c --------------------------------------- */
static char s_pinged[8][64]; // each `ping` that ran
static int s_pings;
static int64_t s_net_up_at; // Wi-Fi joins at this moment

bool board_settings_were_reset(void)
{
    return false;
}
void board_log_stacks(const char *when)
{
}
battery_t board_battery(void)
{
    return (battery_t){0};
}
bool board_set_tz(const char *tz)
{
    return true;
}
void update_trial_check(void)
{
}
bool update_on_trial(void)
{
    return false;
}
const char *update_signatures(void)
{
    return NULL;
}
const char *update_version(void)
{
    return "20261219.120000";
}
void cmd_update(int argc, char **argv)
{
}
void ping_run(const char *host)
{
    if (s_pings < 8) snprintf(s_pinged[s_pings++], sizeof(s_pinged[0]), "%s", host);
}
net_info_t net_info(void)
{
    return (net_info_t){.state = stub_now_us >= s_net_up_at ? NET_UP : NET_JOINING, .ssid = "home"};
}
bool net_wait_up(uint32_t timeout_ms)
{
    return net_info().state == NET_UP;
}
clock_verdict_t net_time_news(int64_t *net, int64_t *then)
{
    return CLOCK_TAKE;
}
bool net_time_refused(int64_t *net)
{
    return false;
}
bool net_time_take(void)
{
    return false;
}
void wifi_screen(void)
{
}

/* ---- vpn.c: no tunnel ------------------------------------------------------------------ */
vpn_state_t vpn_state(void)
{
    return VPN_NONE;
}
bool vpn_wait_up(unsigned timeout_ms)
{
    return false;
}
bool vpn_covers(const char *host)
{
    return false;
}
bool vpn_public_key(char *out, size_t cap)
{
    return false;
}
bool vpn_set(const char *address, const char *peer_key, const char *endpoint, const char *network)
{
    return false;
}
bool vpn_valid(const char *address, const char *peer, const char *endpoint, const char *network)
{
    return false;
}
bool vpn_set_psk(const char *psk)
{
    return false;
}
secret_t vpn_psk(void)
{
    return SECRET_NONE;
}
void vpn_restart(void)
{
}

/* ---- vault.c: a passphrase, PASS, given at the start ------------------------------------- */
static vault_state_t s_vault = VAULT_OPEN;

vault_state_t vault_state(void)
{
    return s_vault;
}
bool vault_damaged(void)
{
    return false;
}
unsigned vault_wait_seconds(void)
{
    return 0;
}
bool vault_unlock(const char *passphrase)
{
    if (strcmp(passphrase, PASS)) return false;
    s_vault = VAULT_OPEN;
    return true;
}
bool vault_lock(void)
{
    s_vault = VAULT_LOCKED;
    return true;
}
bool vault_protect(const char *passphrase)
{
    return false;
}
bool vault_off(void)
{
    return false;
}
bool vault_forget(void)
{
    return false;
}
secret_t secret_get(const char *ns, const char *key, char *out, size_t cap)
{
    return s_vault == VAULT_LOCKED ? SECRET_LOCKED : SECRET_NONE;
}
bool secret_set(const char *ns, const char *key, const char *value)
{
    return false;
}

/* ---- The server: a fake libssh ------------------------------------------------------------ */
// What the server sends, at what time; bytes NULL: the connection breaks off then.
typedef struct {
    int64_t at;
    const char *bytes;
} said_t;
static said_t s_said[8];
static int s_nsaid, s_next_said;
static bool s_server_away;     // nobody answers: every connection fails
static int64_t s_connects[16]; // when each connection was made
static int s_nconnects;
static char s_got[256]; // what the session sent the server
static size_t s_got_len;

static void say(double sec, const char *bytes)
{
    s_said[s_nsaid++] = (said_t){S(sec), bytes};
}

struct ssh_session_struct {
    int fd;
    bool connected;
};
struct ssh_channel_struct {
    ssh_session s;
};
struct ssh_key_struct {
    int unused;
};

int ssh_init(void)
{
    return SSH_OK;
}
ssh_session ssh_new(void)
{
    ssh_session s = calloc(1, sizeof(*s));
    s->fd = -1;
    return s;
}
void ssh_free(ssh_session s)
{
    if (s->fd >= 0) close(s->fd);
    free(s);
}
int ssh_options_set(ssh_session s, enum ssh_options_e type, const void *value)
{
    if (type == SSH_OPTIONS_FD) s->fd = *(const socket_t *)value;
    return SSH_OK;
}
int ssh_connect(ssh_session s)
{
    if (s_nconnects < 16) s_connects[s_nconnects++] = stub_now_us;
    s->connected = !s_server_away;
    return s->connected ? SSH_OK : SSH_ERROR;
}
void ssh_disconnect(ssh_session s)
{
}
const char *ssh_get_error(void *s)
{
    return "the server went away";
}
int ssh_get_error_code(void *s)
{
    return SSH_NO_ERROR;
}
const char *ssh_get_serverbanner(ssh_session s)
{
    return s->connected ? "SSH-2.0-fake" : NULL;
}
int ssh_is_connected(ssh_session s)
{
    return s->connected;
}
void ssh_set_blocking(ssh_session s, int blocking)
{
}
void ssh_set_message_callback(ssh_session s, int (*fn)(ssh_session, ssh_message, void *),
                              void *data)
{
}
int ssh_send_keepalive(ssh_session s)
{
    return SSH_OK;
}
int ssh_get_server_publickey(ssh_session s, ssh_key *key)
{
    *key = calloc(1, sizeof(**key));
    return SSH_OK;
}
int ssh_get_publickey_hash(const ssh_key key, enum ssh_publickey_hash_type type,
                           unsigned char **hash, size_t *len)
{
    *hash = calloc(1, 32);
    *len = 32;
    return SSH_OK;
}
char *ssh_get_fingerprint_hash(enum ssh_publickey_hash_type type, unsigned char *hash, size_t len)
{
    return strdup(SERVER_FP);
}
void ssh_clean_pubkey_hash(unsigned char **hash)
{
    free(*hash);
    *hash = NULL;
}
void ssh_string_free_char(char *s)
{
    free(s);
}
enum ssh_keytypes_e ssh_key_type(const ssh_key key)
{
    return SSH_KEYTYPE_ED25519;
}
const char *ssh_key_type_to_char(enum ssh_keytypes_e type)
{
    return type == SSH_KEYTYPE_ED25519 ? "ssh-ed25519" : "unknown";
}
enum ssh_keytypes_e ssh_key_type_from_name(const char *name)
{
    return !strcmp(name, "ssh-ed25519") ? SSH_KEYTYPE_ED25519 : SSH_KEYTYPE_UNKNOWN;
}
void ssh_key_free(ssh_key key)
{
    free(key);
}
int ssh_pki_import_privkey_base64(const char *b64, const char *passphrase, void *auth_fn,
                                  void *auth_data, ssh_key *key)
{
    return SSH_ERROR;
}
int ssh_pki_export_privkey_base64(const ssh_key key, const char *passphrase, void *auth_fn,
                                  void *auth_data, char **b64)
{
    return SSH_ERROR;
}
int ssh_pki_export_pubkey_base64(const ssh_key key, char **b64)
{
    return SSH_ERROR;
}
int ssh_pki_import_pubkey_base64(const char *b64, enum ssh_keytypes_e type, ssh_key *key)
{
    return SSH_ERROR;
}
int ssh_pki_generate(enum ssh_keytypes_e type, int bits, ssh_key *key)
{
    return SSH_ERROR;
}
// The server lets us in at once: no password to ask for
int ssh_userauth_none(ssh_session s, const char *user)
{
    return SSH_AUTH_SUCCESS;
}
int ssh_userauth_list(ssh_session s, const char *user)
{
    return 0;
}
int ssh_userauth_try_publickey(ssh_session s, const char *user, const ssh_key key)
{
    return SSH_AUTH_DENIED;
}
int ssh_userauth_publickey(ssh_session s, const char *user, const ssh_key key)
{
    return SSH_AUTH_DENIED;
}
int ssh_userauth_password(ssh_session s, const char *user, const char *password)
{
    return SSH_AUTH_DENIED;
}
int ssh_userauth_kbdint(ssh_session s, const char *user, const char *submethods)
{
    return SSH_AUTH_DENIED;
}
int ssh_userauth_kbdint_getnprompts(ssh_session s)
{
    return 0;
}
const char *ssh_userauth_kbdint_getprompt(ssh_session s, unsigned i, char *echo)
{
    return NULL;
}
int ssh_userauth_kbdint_setanswer(ssh_session s, unsigned i, const char *answer)
{
    return SSH_ERROR;
}
ssh_channel ssh_channel_new(ssh_session s)
{
    ssh_channel ch = calloc(1, sizeof(*ch));
    ch->s = s;
    return ch;
}
int ssh_channel_open_session(ssh_channel ch)
{
    return SSH_OK;
}
int ssh_channel_request_env(ssh_channel ch, const char *name, const char *value)
{
    return SSH_OK;
}
int ssh_channel_request_pty_size_modes(ssh_channel ch, const char *term, int cols, int rows,
                                       const unsigned char *modes, size_t modes_len)
{
    return SSH_OK;
}
int ssh_channel_request_shell(ssh_channel ch)
{
    return SSH_OK;
}
int ssh_channel_request_exec(ssh_channel ch, const char *cmd)
{
    return SSH_OK;
}
int ssh_channel_change_pty_size(ssh_channel ch, int cols, int rows)
{
    return SSH_OK;
}
int ssh_channel_read_nonblocking(ssh_channel ch, void *dest, uint32_t count, int is_stderr)
{
    if (is_stderr || s_next_said >= s_nsaid || s_said[s_next_said].at > stub_now_us) return 0;
    const char *b = s_said[s_next_said++].bytes;
    if (!b) {
        ch->s->connected = false;
        return SSH_ERROR;
    }
    const size_t n = strlen(b) < count ? strlen(b) : count;
    memcpy(dest, b, n);
    return n;
}
int ssh_channel_read_timeout(ssh_channel ch, void *dest, uint32_t count, int is_stderr,
                             int timeout_ms)
{
    return 0;
}
uint32_t ssh_channel_window_size(ssh_channel ch)
{
    return 1 << 20; // only the voice channel asks, and there is none here
}
int ssh_channel_write(ssh_channel ch, const void *data, uint32_t len)
{
    const size_t n = len < sizeof(s_got) - 1 - s_got_len ? len : sizeof(s_got) - 1 - s_got_len;
    memcpy(s_got + s_got_len, data, n);
    s_got_len += n;
    s_got[s_got_len] = '\0';
    return len;
}
int ssh_channel_is_closed(ssh_channel ch)
{
    return 0;
}
int ssh_channel_is_eof(ssh_channel ch)
{
    return 0;
}
int ssh_channel_get_exit_state(ssh_channel ch, uint32_t *exit_code, char **exit_signal,
                               int *core_dumped)
{
    return SSH_ERROR;
}
int ssh_channel_close(ssh_channel ch)
{
    return SSH_OK;
}
void ssh_channel_free(ssh_channel ch)
{
    free(ch);
}

/* ---- Running a case ---------------------------------------------------------------------- */
static const char *s_case;
static int s_port; // of the socket on 127.0.0.1 that stands for the server

static void fail(const char *what, const char *cond)
{
    printf("FAIL seams %s: %s: %s\nThe console showed (\\e is ESC), at the end:\n", s_case, what,
           cond);
    const char *p = s_console_len > 3000 ? s_console + s_console_len - 3000 : s_console;
    for (; *p; p++) {
        if (*p == '\x1b')
            printf("\\e");
        else if (*p != '\r')
            putchar(*p);
    }
    printf("\n");
    exit(1);
}
#define CHECK(what, cond)                            \
    do {                                             \
        if (!(cond)) fail(what, #cond);              \
        printf("ok   seams %s: %s\n", s_case, what); \
    } while (0)

// A Tab5 with a passphrase, given at the start, that locks itself after a
// minute without a key press, and knows the server's key. With `auto`, the
// shell connects to it at the start.
static void setup(bool with_auto)
{
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof(a);
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof(a)) || listen(fd, 16) ||
        getsockname(fd, (struct sockaddr *)&a, &len)) {
        perror("seams: a socket on 127.0.0.1");
        exit(1);
    }
    s_port = ntohs(a.sin_port);
    char host[64];
    snprintf(host, sizeof(host), "u@127.0.0.1:%d", s_port);
    setting_set("hosts", "pc", host);
    if (with_auto) setting_set(MY_SETTINGS, "auto", "pc");
    setting_set(MY_SETTINGS, "lock_after", "1");
    term_init(30, 100);
    ssh_pin_host("127.0.0.1", s_port, "ssh-ed25519", SERVER_FP);
}

// Starts the tasks as main.c does and lets them run until the clock reaches `end` seconds.
static void run(double end)
{
    pthread_mutex_lock(&s_m); // whoever runs holds it: now this thread
    keyboard_start();
    task_new(shell_task, "shell", 5); // main.c: priority 5
    s_end_us = S(end);
    s_cur = pick();
    pthread_cond_signal(&s_cur->turn);
    while (!s_over)
        pthread_cond_wait(&s_over_cv, &s_m);
}

static int64_t s_seen_at[8]; // what the probes saw, for the checks afterwards
static bool s_seen[8];
static int s_nseen;
static uint32_t now_ms(void)
{
    return stub_now_us / 1000;
}
static void look_mark(void) // the "needs you" mark, as the screen would ask for it
{
    s_seen_at[s_nseen] = stub_now_us;
    s_seen[s_nseen++] = term_attention(now_ms());
}
static void look_locked(void)
{
    s_seen_at[s_nseen] = stub_now_us;
    s_seen[s_nseen++] = s_covered;
}

// Connections made from `from` to `to` seconds
static int connects(double from, double to)
{
    int n = 0;
    for (int i = 0; i < s_nconnects; i++)
        n += s_connects[i] >= S(from) && s_connects[i] < S(to);
    return n;
}

#define PROMPT "tab5" C_0 " > "

/* ---- The cases ------------------------------------------------------------------------- */
// 1. `auto` waits between tries (30 s by then) when the Tab5 locks itself. The
// wait goes on to its end, through the lock and the unlock, and the tries go
// on: the lock is no key press. Before the fix: auto stopped at the lock.
static void case_auto_backoff(void)
{
    s_case = "auto waiting between tries, the lock comes";
    setup(true);
    s_server_away = true; // tries at 0, 2, 6, 14, 30, 60, then every 30 s
    at(61, look_locked);  // the lock came at 60.2 s, while auto waited (60 to 90 s)
    type(75, PASS "\r");  // unlocked while it still waits
    run(125);
    CHECK("the Tab5 locked itself during the wait", s_seen[0] && s_lock_screens == 1);
    CHECK("the lock's blanks woke the waiting shell", s_blank_wakes > 0);
    CHECK("unlocked", !s_covered && s_vault == VAULT_OPEN);
    CHECK("tries before the lock: 0, 2, 6, 14, 30, 60 s",
          connects(0, 61) == 6 && s_connects[5] == S(60));
    CHECK("auto goes on trying after the lock and the unlock: 90 and 120 s",
          s_nconnects == 8 && s_connects[6] == S(90) && s_connects[7] == S(120));
    CHECK("never back at the prompt", !saw(PROMPT));
}

// 1b. The same while `auto` waits for Wi-Fi (it looks five times a second).
// Before the fix: auto stopped at the lock.
static void case_auto_network(void)
{
    s_case = "auto waiting for Wi-Fi, the lock comes";
    setup(true);
    s_net_up_at = S(80); // no Wi-Fi until then
    at(61, look_locked);
    type(70, PASS "\r");
    run(85);
    CHECK("the Tab5 locked itself during the wait", s_seen[0]);
    CHECK("the lock's blanks woke the waiting shell", s_blank_wakes > 0);
    CHECK("auto went on waiting, and connected when Wi-Fi came",
          s_nconnects == 1 && s_connects[0] >= S(80));
    CHECK("never back at the prompt", !saw(PROMPT));
}

// 2. A session whose server asked for attention (OSC 9): the mark stays on
// through the lock (the lock screen shows it) and the unlock, until a key goes
// to the session. Before the fix: the lock took the mark off.
static void case_mark_survives(void)
{
    s_case = "the \"needs you\" mark and the lock";
    setup(true);
    say(1, "welcome\r\n");
    say(5, "\x1b]9;Claude\x1b\\");
    at(6, look_mark);
    at(61, look_locked); // locked at 60.2 s
    at(61, look_mark);
    type(70, PASS "\r");
    at(71, look_locked);
    at(71, look_mark);
    type(72, "x");
    at(73, look_mark);
    run(75);
    CHECK("connected once, the session runs", s_nconnects == 1 && saw("welcome"));
    CHECK("the mark is on after OSC 9", s_seen[0]);
    CHECK("locked, and the lock's blanks woke the session", s_seen[1] && s_blank_wakes > 0);
    CHECK("the mark survives the lock: the lock screen can show it", s_seen[2]);
    CHECK("unlocked", !s_seen[3]);
    CHECK("the mark survives the unlock", s_seen[4]);
    CHECK("a key to the session takes it off", !s_seen[5]);
    CHECK("the server got that key, and nothing from the lock", !strcmp(s_got, "x"));
}

// 2b. The server asks for attention while the Tab5 is locked. Before the fix:
// the unlock took the mark off.
static void case_mark_while_locked(void)
{
    s_case = "the \"needs you\" mark comes while locked";
    setup(true);
    say(65, "\x1b]9;Claude\x1b\\");
    at(66, look_locked);
    at(66, look_mark);
    type(70, PASS "\r");
    at(71, look_mark);
    run(72);
    CHECK("locked, the lock screen can show the mark", s_seen[0] && s_seen[1]);
    CHECK("the unlock's blanks woke the session", s_blank_wakes > 0);
    CHECK("the mark is still on after the unlock", s_seen[2]);
    CHECK("nothing reached the server", s_got_len == 0);
}

// 3. Keys typed before the lock, or on the lock screen, never reach the
// console after the unlock. `lock` typed with more behind it (the same burst
// over USB) wipes what is behind it; what follows the passphrase on the lock
// screen goes the same way.
static void case_typed_ahead_console(void)
{
    s_case = "keys typed ahead, at the console";
    setup(false);
    type(1, "lock\rping ahead\r");
    at(2, look_locked);
    type(5, PASS "\rping lockscreen\r");
    type(8, "ping after\r");
    run(10);
    CHECK("`lock` locked", s_seen[0] && s_lock_screens == 1);
    CHECK("unlocked", !s_covered);
    CHECK("nothing typed before the lock or on the lock screen ran, or was shown",
          !saw("ahead") && !saw("lockscreen") && !saw("correct"));
    CHECK("the console reads keys again after the unlock",
          s_pings == 1 && !strcmp(s_pinged[0], "after"));
}

// 3b. The same in a session: keys typed on the lock screen never reach the
// server, before or after the unlock.
static void case_typed_ahead_session(void)
{
    s_case = "keys typed while locked, in a session";
    setup(true);
    type(1, "a");                         // the lock comes a minute later, at 61.2 s
    type(63, "wrong\r");                  // on the lock screen
    type(65, PASS "\recho lockscreen\r"); // the passphrase, and more in the same burst
    type(70, "b");
    run(72);
    CHECK("locked once, and unlocked", s_lock_screens == 1 && !s_covered);
    CHECK("only what was typed into the session reached the server", !strcmp(s_got, "ab"));
}

// 4. The session breaks off while the Tab5 is locked: `auto` tries again only
// after the unlock (this Tab5's key is locked), and the session's mark is
// gone with it (term_reset()).
static void case_drop_while_locked(void)
{
    s_case = "the session breaks off while locked";
    setup(true);
    say(5, "\x1b]9;Claude\x1b\\");
    at(6, look_mark);
    say(65, NULL); // the connection breaks off
    at(66, look_mark);
    type(80, PASS "\r");
    run(85);
    CHECK("the mark was on", s_seen[0]);
    CHECK("the session's end takes the mark off", !s_seen[1]);
    CHECK("no try while locked, one right after the unlock",
          s_nconnects == 2 && connects(65, 80) == 0 && connects(80, 81) == 1);
    CHECK("never back at the prompt", !saw(PROMPT));
}

// 4b. A real key while `auto` waits still stops it, and is not typed at the prompt.
static void case_key_stops_auto(void)
{
    s_case = "a key stops auto";
    setup(true);
    s_server_away = true; // tries at 0 and 2 s, then a wait until 6 s
    type(3, "x");
    type(4, "ping 1\r");
    run(8);
    CHECK("auto stopped at the key", s_nconnects == 2 && saw(PROMPT));
    CHECK("the key only stopped it: the next line is what was typed after it",
          s_pings == 1 && !strcmp(s_pinged[0], "1"));
}

static int s_failed;

static void fork_case(void (*fn)(void))
{
    fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
        alarm(60); // a case that hangs is a failure too
        fn();
        exit(0); // with the leak check
    }
    int status;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status)) {
        if (WIFSIGNALED(status))
            printf("FAIL seams: a case ended with signal %d\n", WTERMSIG(status));
        s_failed = 1;
    }
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    fork_case(case_auto_backoff);
    fork_case(case_auto_network);
    fork_case(case_mark_survives);
    fork_case(case_mark_while_locked);
    fork_case(case_typed_ahead_console);
    fork_case(case_typed_ahead_session);
    fork_case(case_drop_while_locked);
    fork_case(case_key_stops_auto);
    if (!s_failed) printf("seams: all passed\n");
    return s_failed;
}
