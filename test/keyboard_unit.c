/*
 * PC test of main/keyboard.c, where keys come from: the Tab5 Keyboard on its
 * I2C bus, and bytes typed over the USB cable. Run by test/run.sh (unit mode).
 *
 * keyboard.c is built unchanged, as on the Tab5, with the real keymap.c and
 * usbkeys.c: the headers in test/stubs stand in for ESP-IDF and FreeRTOS, and
 * this file fakes the calls behind them. The keyboard is a small model of its
 * chip (registers, a list of waiting events, the interrupt line, the two
 * lights); the USB cable is a script of what a computer sends. The queues are
 * the stubs' (test/stubs/freertos/queue.h): as in FreeRTOS, taking or dropping
 * an item leaves its bytes in the slot, so a test can see whether a passphrase
 * is still there.
 *
 * Both tasks run here as functions. The keyboard's runs a number of rounds (one
 * vTaskDelay() each) and then a jump (longjmp) ends it; the next run starts it
 * again, with what keyboard.c keeps in static variables (attached, locked)
 * still in place. The USB task runs until the script has nothing more to send.
 *
 * What matters most: what was typed (a passphrase) is written over in the
 * queues by keys_scrub() and the lock, and in the USB task's buffer after each
 * read; while locked, keys go only to the lock screen's queue and Ctrl+T shows
 * nothing; with typing over USB off nothing from the cable becomes a key; a
 * full queue (pasted text) neither hangs nor mixes up the order.
 *
 * Each test runs in a process of its own (fork): keyboard.c keeps its state in
 * static variables that only a restart of the Tab5 would clear.
 */
#define _GNU_SOURCE
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "app.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/usb_serial_jtag.h"
#include "keymap.h"
#include "stubs.h"

/* ---- Checks ------------------------------------------------------------------ */
// To stderr: stdout is what the Tab5 prints over USB, and a test may read it.
static const char *s_test;
static int s_failed;
static void check(const char *what, bool ok, int line)
{
    if (ok) return;
    fprintf(stderr, "     %s, line %d: %s\n", s_test, line, what);
    s_failed++;
}
#define CHECK(c) check(#c, (c), __LINE__)

/* ---- The rest of the app ------------------------------------------------------ */
static int s_scrolled, s_font_steps, s_brightness, s_scroll_calls;
static bool s_attention;
static int s_dumps;
static bool s_lock_in_dump; // the lock comes on after the first row
static bool s_usb_off_in_dump; // typing over USB goes off after the first row
void term_scroll(int lines)
{
    s_scrolled += lines;
    s_scroll_calls++;
}
bool screen_font_step(int step, bool *saved)
{
    CHECK(!saved); // a key has nowhere to say it
    s_font_steps += step;
    return true;
}
int screen_brightness(int delta)
{
    s_brightness += delta;
    return 50 + s_brightness;
}
bool term_attention(uint32_t now_ms)
{
    return s_attention;
}
void screen_status_text(char *out, size_t n)
{
    snprintf(out, n, "[12:00] [Wi-Fi]");
}
void term_dump_text(void (*put)(const char *line, void *arg), void *arg)
{
    s_dumps++;
    put("$ ls", arg);
    if (s_lock_in_dump) keys_lock(true);
    if (s_usb_off_in_dump) keys_usb(false);
    put("notes.txt", arg);
}

// Only the one setting keyboard.c has.
static char s_usb_keys[16];
static bool s_usb_keys_set, s_usb_keys_broken;
bool setting_get(const char *ns, const char *key, char *out, size_t cap)
{
    CHECK(!strcmp(ns, MY_SETTINGS) && !strcmp(key, "usb_keys"));
    out[0] = '\0';
    if (!s_usb_keys_set || strlen(s_usb_keys) >= cap) return false;
    strcpy(out, s_usb_keys);
    return true;
}
bool setting_set(const char *ns, const char *key, const char *value)
{
    CHECK(!strcmp(ns, MY_SETTINGS) && !strcmp(key, "usb_keys"));
    if (s_usb_keys_broken) return false;
    s_usb_keys_set = value != NULL;
    snprintf(s_usb_keys, sizeof(s_usb_keys), "%s", value ? value : "");
    return true;
}

/* ---- The Tab5 Keyboard, on its I2C bus ---------------------------------------- */
#define REG_INT_STATUS 0x01
#define REG_EVENTS     0x02
#define REG_MODE       0x10
#define REG_RGB_MODE   0x11
#define REG_KEY        0x20
#define REG_RGB        0x60
#define REG_VERSION    0xFE
#define KB_INT         50

static struct {
    bool attached;
    uint8_t mode, rgb_mode, rgb[7];
    uint8_t events[64];
    int nevents;
    int extra;          // REG_EVENTS claims this many more than there are
    bool line_released; // REG_INT_STATUS was written since the last event
    int reads, rgb_writes;
} kb = {.mode = 2, .rgb_mode = 0, .rgb = {1, 1, 1, 0, 1, 1, 1}}; // left over from before

static bool s_bus_fails, s_device_fails, s_usb_install_fails;
static struct i2c_master_bus_t *const BUS = (void *)0x100;
static struct i2c_master_dev_t *const DEV = (void *)0x200;

esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *config, i2c_master_bus_handle_t *bus)
{
    CHECK(config->i2c_port == I2C_NUM_0 && config->sda_io_num == 0 && config->scl_io_num == 1);
    if (s_bus_fails) return ESP_FAIL;
    *bus = BUS;
    return ESP_OK;
}
esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *config,
                                    i2c_master_dev_handle_t *dev)
{
    CHECK(bus == BUS && config->device_address == 0x6D);
    if (s_device_fails) return ESP_FAIL;
    *dev = DEV;
    return ESP_OK;
}
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t dev, const uint8_t *data, size_t n,
                              int timeout_ms)
{
    CHECK(dev == DEV && n >= 2);
    if (!kb.attached) return ESP_FAIL;
    if (data[0] == REG_RGB) {
        CHECK(n == 8);
        memcpy(kb.rgb, data + 1, 7);
        kb.rgb_writes++;
        return ESP_OK;
    }
    CHECK(n == 2);
    switch (data[0]) {
    case REG_MODE:     kb.mode = data[1]; break;
    case REG_RGB_MODE: kb.rgb_mode = data[1]; break;
    case REG_EVENTS:
        if (!data[1]) kb.nevents = 0;
        break;
    case REG_INT_STATUS:
        if (!data[1]) kb.line_released = true;
        break;
    default: CHECK(!"a register keyboard.c has no business writing");
    }
    return ESP_OK;
}
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t dev, const uint8_t *data, size_t n,
                                      uint8_t *in, size_t in_n, int timeout_ms)
{
    CHECK(dev == DEV && n == 1 && in_n == 1);
    if (!kb.attached) return ESP_FAIL;
    kb.reads++;
    switch (data[0]) {
    case REG_VERSION: *in = 3; break;
    case REG_EVENTS:
        *in = (uint8_t)(kb.nevents + kb.extra < 255 ? kb.nevents + kb.extra : 255);
        break;
    case REG_KEY:
        if (!kb.nevents) {
            *in = 0xff;
            break;
        }
        *in = kb.events[0];
        memmove(kb.events, kb.events + 1, --kb.nevents);
        break;
    default: CHECK(!"a register keyboard.c has no business reading");
    }
    return ESP_OK;
}
esp_err_t gpio_config(const gpio_config_t *config)
{
    CHECK(config->pin_bit_mask == 1ULL << KB_INT && config->mode == GPIO_MODE_INPUT);
    return ESP_OK;
}
// The interrupt line: low while events wait that nobody has acknowledged.
int gpio_get_level(gpio_num_t gpio)
{
    CHECK(gpio == KB_INT);
    return kb.attached && kb.nevents && !kb.line_released ? 0 : 1;
}

static void kb_event(int row, int col, bool pressed)
{
    if (kb.nevents < (int)sizeof(kb.events))
        kb.events[kb.nevents++] = (uint8_t)((pressed ? 0x80 : 0) | row << 4 | col);
    kb.line_released = false;
}
static void kb_tap(int row, int col)
{
    kb_event(row, col, true);
    kb_event(row, col, false);
}
// Where the lower-case letters are (keymap.c's BASE).
static void kb_type(const char *text)
{
    static const char *rows[] = {"", "", " qwertyuiop", "  asdfghjkl", "  zxcvbnm"};
    for (; *text; text++)
        for (int r = 2; r < 5; r++) {
            const char *at = strchr(rows[r], *text);
            if (at && *text != ' ') kb_tap(r, (int)(at - rows[r]));
        }
}
#define SHIFT 3, 1
#define SYM   3, 0
#define CTRL  4, 0
#define ALT   4, 1
#define UP    3, 11
#define DOWN  4, 11
#define PLUS  0, 12
#define MINUS 0, 11

/* ---- Running the tasks -------------------------------------------------------- */
static jmp_buf s_end;
static int s_rounds, s_stop;
static TickType_t s_last_delay;
static void (*s_meanwhile)(int round); // acts as the other tasks would, before each round
static void (*s_on_delay)(TickType_t ticks);

static void on_delay(TickType_t ticks)
{
    s_last_delay = ticks;
    if (s_on_delay) s_on_delay(ticks);
    if (s_stop && ++s_rounds >= s_stop) longjmp(s_end, 1);
    if (s_meanwhile) s_meanwhile(s_rounds);
}

static TaskFunction_t task(const char *name)
{
    for (int i = stub_ntasks - 1; i >= 0; i--)
        if (!strcmp(stub_tasks[i].name, name)) return stub_tasks[i].fn;
    return NULL;
}

// The keyboard's task, for this many rounds (5 ms each while a keyboard is there).
static void run_kb(int rounds)
{
    TaskFunction_t fn = task("keyboard");
    CHECK(fn != NULL);
    if (!fn) return;
    s_rounds = 0;
    s_stop = rounds;
    if (!setjmp(s_end)) fn(NULL);
    s_stop = 0;
}

// What the computer sends over USB: pieces of bytes, each one read; a piece
// with n == 0 is a pause (the read times out, unless it would wait for ever).
// before() runs just before its piece is read.
typedef struct {
    const char *bytes;
    int n;
    void (*before)(void);
} piece_t;
static const piece_t *s_script;
static int s_pieces, s_next;
static uint8_t *s_last_buf;
static int s_last_n, s_unwiped;

int usb_serial_jtag_read_bytes(void *buf, uint32_t length, uint32_t ticks)
{
    // Whatever came last time must be gone from the buffer by now: it may have been a passphrase.
    for (int i = 0; s_last_buf && i < s_last_n; i++)
        s_unwiped += s_last_buf[i] != 0;
    for (;;) {
        if (s_next == s_pieces) longjmp(s_end, 1);
        const piece_t *p = &s_script[s_next++];
        if (p->before) p->before();
        if (!p->n && ticks == portMAX_DELAY) continue; // only a byte ends this wait
        CHECK((uint32_t)p->n <= length);
        memcpy(buf, p->bytes, p->n);
        s_last_buf = buf;
        s_last_n = p->n;
        if (!p->n) stub_now_us += (int64_t)ticks * 1000;
        return p->n;
    }
}
esp_err_t usb_serial_jtag_driver_install(usb_serial_jtag_driver_config_t *config)
{
    CHECK(config->rx_buffer_size > 0);
    return s_usb_install_fails ? ESP_FAIL : ESP_OK;
}

static void run_usb(const piece_t *script, int pieces)
{
    TaskFunction_t fn = task("serial");
    CHECK(fn != NULL);
    if (!fn) return;
    s_script = script;
    s_pieces = pieces;
    s_next = 0;
    s_last_buf = NULL;
    if (!setjmp(s_end)) fn(NULL);
    CHECK(s_unwiped == 0);
}
#define TEXT(s) {s, sizeof(s) - 1, NULL}
#define PAUSE   {"", 0, NULL}
#define RUN_USB(...)                                                   \
    do {                                                               \
        static const piece_t script_[] = {__VA_ARGS__};                \
        run_usb(script_, (int)(sizeof(script_) / sizeof(script_[0]))); \
    } while (0)

// What the Tab5 printed over USB (the screen dump): stdout goes to a file.
static FILE *s_out;
static char s_printed[4096];
static const char *printed(void)
{
    fflush(stdout);
    rewind(s_out);
    const size_t n = fread(s_printed, 1, sizeof(s_printed) - 1, s_out);
    s_printed[n] = '\0';
    return s_printed;
}

/* ---- Helpers ------------------------------------------------------------------ */
static QueueHandle_t keyq(void) // keyboard_start() makes this one first
{
    return stub_queues[0];
}
static QueueHandle_t lockq(void)
{
    return stub_queues[1];
}
// Every slot all zero: nothing that was ever typed is left in it.
static bool blank(QueueHandle_t q)
{
    for (unsigned i = 0; i < q->length * q->item_size; i++)
        if (q->storage[i]) return false;
    return true;
}
// Is this text anywhere in the slots, as characters of key events?
static bool in_slots(QueueHandle_t q, const char *text)
{
    const size_t n = strlen(text);
    for (unsigned start = 0; start < q->length; start++) {
        size_t i = 0;
        for (; i < n; i++) {
            key_event_t k;
            memcpy(&k, q->storage + (start + i) % q->length * q->item_size, sizeof(k));
            if (k.code != KEY_CHAR || k.cp != (uint8_t)text[i]) break;
        }
        if (i == n) return true;
    }
    return false;
}
// The keys waiting, as text: characters as they are, other keys as <code>.
static const char *take_all(bool (*get)(key_event_t *, uint32_t))
{
    static char out[512];
    size_t len = 0;
    key_event_t k;
    out[0] = '\0';
    while (get(&k, 0) && len < sizeof(out) - 16) {
        if (k.code == KEY_CHAR && !k.mods)
            len += snprintf(out + len, sizeof(out) - len, "%c", (char)k.cp);
        else
            len += snprintf(out + len, sizeof(out) - len, "<%d:%d:%u>", k.code, k.mods,
                            (unsigned)k.cp);
    }
    return out;
}
static const char *keys(void)
{
    return take_all(keys_get);
}
static const char *locked_keys(void)
{
    return take_all(keys_get_locked);
}

/* ---- Starting --------------------------------------------------------------- */
static void t_start(void)
{
    stub_now_us = 7000 * 1000LL;
    keyboard_start();
    CHECK(stub_nqueues == 2 && keyq()->length == 64 && lockq()->length == 32);
    CHECK(keyq()->item_size == sizeof(key_event_t));
    CHECK(stub_ntasks == 2 && task("keyboard") && task("serial"));
    // A key is read even while the shell is busy
    CHECK(stub_tasks[0].priority > stub_tasks[1].priority);
    CHECK(keys_usb_on() && !keyboard_present());
    CHECK(keys_idle_ms() == 0);
    stub_now_us += 1500 * 1000LL;
    CHECK(keys_idle_ms() == 1500);
    key_event_t k;
    CHECK(!keys_get(&k, 100) && !keys_get_locked(&k, 0));
    CHECK(stub_now_us == 8600 * 1000LL); // keys_get() waited as long as it was asked to
}

// "usb off" is remembered over a restart; on again erases the setting.
static void t_usb_setting(void)
{
    s_usb_keys_set = true;
    strcpy(s_usb_keys, "off");
    keyboard_start();
    CHECK(!keys_usb_on());
    CHECK(keys_usb(true) && keys_usb_on() && !s_usb_keys_set);
    CHECK(keys_usb(false) && !keys_usb_on() && s_usb_keys_set && !strcmp(s_usb_keys, "off"));
    // Not saved: switched all the same, until the next start, and `usb keys` says so
    s_usb_keys_broken = true;
    CHECK(!keys_usb(true) && keys_usb_on() && s_usb_keys_set);
}

// Something else in the setting, or one too long to read: typing over USB stays on.
static void t_usb_setting_other(void)
{
    s_usb_keys_set = true;
    strcpy(s_usb_keys, "offline");
    keyboard_start();
    CHECK(keys_usb_on());
}

static void t_no_i2c_bus(void)
{
    s_bus_fails = true;
    keyboard_start();
    CHECK(stub_ntasks == 1 && task("serial") && !task("keyboard"));
}
static void t_no_i2c_device(void)
{
    s_device_fails = true;
    keyboard_start();
    CHECK(stub_ntasks == 1 && task("serial"));
}
static void t_no_usb(void)
{
    s_usb_install_fails = true;
    keyboard_start();
    CHECK(stub_ntasks == 1 && task("keyboard"));
}

/* ---- The Tab5 Keyboard ---------------------------------------------------------- */
// Nothing answers: it looks once a second. Then one is plugged in and set up.
static void t_attach(void)
{
    keyboard_start();
    run_kb(3);
    CHECK(!keyboard_present() && s_last_delay == 1000);
    kb.attached = true;
    kb_tap(3, 2); // left over from before: dropped
    run_kb(1);
    CHECK(keyboard_present());
    CHECK(kb.mode == 0 && kb.rgb_mode == 1 && kb.nevents == 0 && kb.line_released);
    CHECK(kb.rgb_writes == 1 && !memcmp(kb.rgb, (uint8_t[7]){0}, 7)); // both lights out
    run_kb(2);
    CHECK(s_last_delay == 5 && !strcmp(keys(), ""));
}

static void attached(void)
{
    keyboard_start();
    kb.attached = true;
    run_kb(1);
    CHECK(keyboard_present());
}

static void t_keys(void)
{
    attached();
    stub_now_us += 60 * 1000000LL;
    CHECK(keys_idle_ms() >= 60000);
    kb_type("hello");
    run_kb(2);
    CHECK(!strcmp(keys(), "hello"));
    CHECK(keys_idle_ms() < 20 && kb.line_released);
    kb_tap(SHIFT);
    kb_type("x");
    kb_tap(UP);
    run_kb(2);
    char want[32];
    snprintf(want, sizeof(want), "X<%d:0:0>", KEY_UP);
    CHECK(!strcmp(keys(), want));
}

// A held key repeats; the first pause is longer.
static void t_repeat(void)
{
    attached();
    kb_event(3, 2, true);
    run_kb(80); // 400 ms
    CHECK(!strcmp(keys(), "a"));
    run_kb(20); // 100 ms more: repeats every 33 ms
    const char *got = keys();
    CHECK(!strcmp(got, "aaa") || !strcmp(got, "aaaa"));
    kb_event(3, 2, false);
    run_kb(100);
    CHECK(!strcmp(keys(), ""));
}

// With the interrupt line high and nothing to say, the keyboard is asked only
// every 250 ms (to notice it being unplugged): the bus stays quiet. When the
// line goes low, it is asked at once.
static void type_q(int round)
{
    if (round == 3) kb_type("q");
}
static void t_quiet_bus(void)
{
    attached();
    int reads = kb.reads;
    run_kb(200); // a second
    CHECK(kb.reads - reads == 4);
    reads = kb.reads;
    s_meanwhile = type_q;
    run_kb(6);
    s_meanwhile = NULL;
    CHECK(!strcmp(keys(), "q"));
    // The first round's look, then the line: events, press, release
    CHECK(kb.reads - reads == 1 + 1 + 2);
}

// It says more events wait than it ever sends: at most 32 a round, and the
// first 0xFF ends the round.
static void t_events_capped(void)
{
    attached();
    kb.extra = 200;
    kb_type("ab");
    run_kb(1);
    CHECK(!strcmp(keys(), "ab") && kb.line_released);
    kb.extra = 0;
    for (int i = 0; i < 20; i++)
        kb_type("z"); // 40 events
    const int reads = kb.reads;
    run_kb(1);
    CHECK(kb.reads - reads == 1 + 32 && kb.nevents == 8);
    run_kb(1);
    CHECK(kb.nevents == 0 && !strcmp(keys(), "zzzzzzzzzzzzzzzzzzzz"));
}

// Taken off while a key is held: from the first failed read on the key no
// longer repeats, and after four it counts as gone. Back on: set up again.
static void t_removed(void)
{
    attached();
    kb_event(3, 2, true);
    run_kb(2);
    CHECK(!strcmp(keys(), "a"));
    kb.attached = false;
    run_kb(400); // 2 s
    CHECK(!keyboard_present() && !strcmp(keys(), "") && s_last_delay == 1000);
    kb.attached = true;
    kb.mode = 2;
    run_kb(1);
    CHECK(keyboard_present() && kb.mode == 0);
    run_kb(200);
    CHECK(!strcmp(keys(), "")); // the key held before is not held now
}

// The left light: blue for Shift, purple for Caps Lock; the right one orange
// while a program asks for you. Written only when they change. One run of the
// task: it remembers what it has shown.
static int s_writes;
static void light_steps(int round)
{
    switch (round) {
    case 10:
        CHECK(kb.rgb_writes == s_writes); // nothing changed: nothing written
        kb_tap(SHIFT);
        break;
    case 60:
        CHECK(kb.rgb_writes == s_writes + 1 && kb.rgb[0] == 255 && kb.rgb[2] == 0);
        kb_tap(SHIFT); // the second tap soon after: Caps Lock
        break;
    case 110:
        CHECK(kb.rgb[0] == 255 && kb.rgb[2] == 255 && kb.rgb[5] == 0 && kb.rgb[6] == 0);
        s_attention = true;
        break;
    case 160:
        CHECK(kb.rgb[0] == 255 && kb.rgb[5] == 40 && kb.rgb[6] == 255);
        s_writes = kb.rgb_writes;
        break;
    case 210:
        CHECK(kb.rgb_writes == s_writes);
        s_attention = false;
        kb_tap(SHIFT); // a tap ends Caps Lock
        break;
    case 260: CHECK(!memcmp(kb.rgb, (uint8_t[7]){0}, 7) && kb.rgb_writes == s_writes + 1); break;
    }
}
static void t_lights(void)
{
    attached();
    s_writes = kb.rgb_writes;
    s_meanwhile = light_steps;
    run_kb(270);
    CHECK(kb.rgb_writes == s_writes + 1);
}

// Scrolling, font size and brightness never reach the queue, locked or not,
// but count as somebody being there.
static void t_machine_keys(void)
{
    attached();
    kb_event(SYM, true);
    kb_event(SHIFT, true);
    kb_tap(UP);
    kb_tap(UP);
    kb_tap(DOWN);
    kb_event(SHIFT, false);
    kb_event(SYM, false);
    kb_event(CTRL, true);
    kb_event(ALT, true);
    kb_tap(PLUS);
    kb_tap(MINUS);
    kb_tap(MINUS);
    kb_tap(UP);
    kb_tap(DOWN);
    kb_tap(DOWN);
    kb_event(ALT, false);
    kb_event(CTRL, false);
    stub_now_us += 60 * 1000000LL;
    run_kb(2);
    CHECK(s_scrolled == 5 && s_scroll_calls == 3);
    CHECK(s_font_steps == -1 && s_brightness == -10);
    CHECK(!strcmp(keys(), "") && keys_idle_ms() < 20);
}

// Locked, the scroll keys do nothing: in a program that reads the mouse they
// would send wheel turns to the session. Text size and brightness still work.
static void scroll_and_brighten(void)
{
    kb_event(SYM, true);
    kb_event(SHIFT, true);
    kb_tap(UP);
    kb_tap(DOWN);
    kb_tap(DOWN);
    kb_event(SHIFT, false);
    kb_event(SYM, false);
    kb_event(CTRL, true);
    kb_event(ALT, true);
    kb_tap(UP);
    kb_event(ALT, false);
    kb_event(CTRL, false);
    run_kb(2);
}
static void t_machine_keys_locked(void)
{
    attached();
    keys_lock(true);
    scroll_and_brighten();
    CHECK(s_scroll_calls == 0 && s_brightness == 10);
    CHECK(!strcmp(keys(), "") && !strcmp(locked_keys(), ""));
    keys_lock(false);
    scroll_and_brighten();
    CHECK(s_scroll_calls == 3 && s_scrolled == -5 && s_brightness == 20);
}

/* ---- The lock --------------------------------------------------------------- */
// The keymap follows the keys also while locked, so push-to-talk (ssh.c) has to
// ask keys_locked() too: it must say so for as long as the lock screen is up.
static void t_talk_locked(void)
{
    attached();
    CHECK(!keys_locked());
    keys_lock(true);
    kb_event(4, 0, true);  // Ctrl
    kb_event(4, 13, true); // the space bar
    run_kb(2);
    CHECK(keymap_talk_held() && keys_locked());
    CHECK(!strcmp(keys(), ""));
    kb_event(4, 13, false);
    kb_event(4, 0, false);
    run_kb(2);
    keys_lock(false);
    CHECK(!keymap_talk_held() && !keys_locked());
}

// Typed ahead before the lock: gone, also from the slots. While locked, keys go
// only to the lock screen. After the unlock the passphrase is gone from its
// queue, and the console gets keys again.
static void t_lock(void)
{
    attached();
    kb_type("rm");
    run_kb(1);
    CHECK(in_slots(keyq(), "rm"));
    keys_lock(true);
    CHECK(blank(keyq()) && !strcmp(keys(), ""));
    kb_type("swordfish");
    kb_tap(3, 13); // Enter
    run_kb(2);
    CHECK(keyq()->sends == 64 + 2); // the blanks and "rm": nothing typed while locked
    CHECK(!strcmp(keys(), ""));
    char want[32];
    snprintf(want, sizeof(want), "swordfish<%d:0:0>", KEY_ENTER);
    CHECK(!strcmp(locked_keys(), want));
    CHECK(in_slots(lockq(), "swordfish")); // taken, but still in the slots
    stub_now_us += 30 * 1000000LL;
    keys_lock(false);
    CHECK(blank(lockq()) && keys_idle_ms() == 0);
    kb_type("ls");
    run_kb(1);
    CHECK(!strcmp(keys(), "ls") && !strcmp(locked_keys(), ""));
}

// keys_scrub(): keys taken and keys not taken yet, in either queue.
static void t_scrub(void)
{
    attached();
    kb_type("hunter");
    run_kb(1);
    CHECK(!strcmp(keys(), "hunter"));
    kb_type("two");
    run_kb(1); // not taken yet
    CHECK(in_slots(keyq(), "hunter") && in_slots(keyq(), "two"));
    keys_scrub();
    CHECK(blank(keyq()) && !strcmp(keys(), ""));
    keys_lock(true);
    kb_type("swordfish");
    run_kb(1);
    key_event_t k;
    CHECK(keys_get_locked(&k, 0) && k.cp == 's');
    CHECK(in_slots(lockq(), "swordfish"));
    keys_scrub();
    CHECK(blank(lockq()) && !strcmp(locked_keys(), ""));
    keys_lock(false);
    kb_type("ok");
    run_kb(1);
    CHECK(!strcmp(keys(), "ok")); // and they work as before
}

// A reader that waits while a queue is wiped: on the Tab5 the first blank of
// the scrub wakes it. A blank is no key: it waits on for the rest of its time,
// and gets the key that comes then, or nothing.
static QueueHandle_t s_waited_on;
static int s_wakes;
static bool blank_then_key(void)
{
    const key_event_t blank = {0}, a = {.code = KEY_CHAR, .cp = 'a'};
    xQueueSend(s_waited_on, ++s_wakes == 1 ? &blank : &a, 0);
    return true;
}
static bool only_a_blank(void)
{
    const key_event_t blank = {0};
    return ++s_wakes == 1 && xQueueSend(s_waited_on, &blank, 0) == pdTRUE;
}
static void t_blank_while_waiting(void)
{
    attached();
    bool (*const got[])(key_event_t *, uint32_t) = {keys_get, keys_get_locked};
    for (int i = 0; i < 2; i++) {
        key_event_t k;
        s_waited_on = i ? lockq() : keyq();
        s_wakes = 0;
        stub_on_wait = blank_then_key;
        CHECK(got[i](&k, 1000) && k.code == KEY_CHAR && k.cp == 'a');
        s_wakes = 0;
        stub_on_wait = only_a_blank;
        const int64_t before = stub_now_us;
        CHECK(!got[i](&k, 1000));
        // the whole second, not cut short by the blank
        CHECK(stub_now_us - before == 1000 * 1000LL);
        stub_on_wait = NULL;
    }
}

// The lock on the other core, in the middle of a key's way. push() takes two
// steps: it chooses a queue (locked or not), then sends to it. The keyboard and
// USB tasks are not pinned to a core, so the lock task (keys_lock()) can run on
// the other one between the two steps. Here it runs there, at the start of the
// key's send, unless keyboard.c holds a mutex then: on the Tab5 the lock task
// would wait for it, so here it runs after the send.
static bool s_lock_on, s_lock_ran, s_lock_waits;
static void lock_meanwhile(QueueHandle_t q, const void *item)
{
    const key_event_t *k = item;
    if (s_lock_ran || k->code == KEY_NONE) return; // the scrub's blanks are the lock's own sends
    s_lock_ran = true;
    for (int i = 0; i < stub_nmutexes; i++)
        if (stub_mutexes[i]->held) s_lock_waits = true;
    if (!s_lock_waits) keys_lock(s_lock_on);
}
static void type_while_locking(const char *text, bool on)
{
    s_lock_on = on;
    s_lock_ran = s_lock_waits = false;
    stub_on_send = lock_meanwhile;
    kb_type(text);
    run_kb(1);
    stub_on_send = NULL;
    CHECK(s_lock_ran);
    if (s_lock_waits) keys_lock(on);
}
static void t_lock_during_send(void)
{
    attached();
    // A key typed as the Tab5 locks itself: it must not land in the console's
    // queue after the lock wiped it. The shell, waiting in keys_get(), would
    // take it behind the lock screen, and send it to a session.
    type_while_locking("x", true);
    CHECK(!strcmp(keys(), "") && blank(keyq()));
    // A key typed as the passphrase is taken: it must not stay in the lock
    // screen's queue after the unlock wiped it, to be the first letter of the
    // next passphrase.
    type_while_locking("y", false);
    CHECK(blank(lockq()));
    keys_lock(true);
    CHECK(!strcmp(locked_keys(), ""));
    for (int i = 0; i < stub_nmutexes; i++)
        CHECK(!stub_mutexes[i]->held);
}

/* ---- Typing over USB --------------------------------------------------------- */
static void t_usb_keys(void)
{
    keyboard_start();
    stub_now_us += 60 * 1000000LL;
    RUN_USB(TEXT("ls -l\r\n"), TEXT("\x1b[A\x1b"), PAUSE, TEXT("\x03"));
    char want[64];
    snprintf(want, sizeof(want), "ls -l<%d:0:0><%d:0:0><%d:0:0><1:%d:99>", KEY_ENTER, KEY_UP,
             KEY_ESC, MOD_CTRL);
    CHECK(!strcmp(keys(), want));
    CHECK(keys_idle_ms() == 0);
}

// Ctrl+T prints the screen as text.
static void t_usb_dump(void)
{
    keyboard_start();
    RUN_USB(TEXT("a\x14"));
    CHECK(s_dumps == 1);
    CHECK(!strcmp(printed(), "--- screen\n|$ ls\n|notes.txt\n"
                             "--- status [12:00] [Wi-Fi]\n--- end\n"));
    CHECK(!strcmp(keys(), "a"));
}

// Locked: Ctrl+T shows nothing (it would show what the lock hides), and what is
// typed goes to the lock screen only.
static void t_usb_locked(void)
{
    keyboard_start();
    keys_lock(true);
    RUN_USB(TEXT("\x14swordfish\x14\r"));
    CHECK(s_dumps == 0 && !strcmp(printed(), ""));
    CHECK(!strcmp(keys(), ""));
    char want[32];
    snprintf(want, sizeof(want), "swordfish<%d:0:0>", KEY_ENTER);
    CHECK(!strcmp(locked_keys(), want));
}

// Locked in the middle of a dump (the computer reads it slowly): the rest stays hidden.
static void t_usb_locked_during_dump(void)
{
    keyboard_start();
    s_lock_in_dump = true;
    RUN_USB(TEXT("\x14"));
    s_lock_in_dump = false;
    CHECK(s_dumps == 1);
    CHECK(!strcmp(printed(), "--- screen\n|$ ls\n--- end\n"));
}

// Off: bytes are read (the driver's buffer must not fill up) and wiped, and
// nothing comes of them: no key, no screen dump, also no Esc.
static void t_usb_off(void)
{
    keyboard_start();
    keys_usb(false);
    RUN_USB(TEXT("rm -rf ~\r"), TEXT("\x14"), TEXT("\x1b"), PAUSE, TEXT("\x1b[A"));
    CHECK(!strcmp(keys(), "") && s_dumps == 0 && !strcmp(printed(), ""));
    keys_usb(true);
    RUN_USB(TEXT("ok"));
    CHECK(!strcmp(keys(), "ok"));
}

// Switched off while an Esc waits for its 30 ms: it doesn't come out afterwards
// (and the x before it, still waiting in the queue, goes with the switch).
static void usb_off(void)
{
    keys_usb(false);
}
static void t_usb_off_during_esc(void)
{
    keyboard_start();
    RUN_USB(TEXT("x\x1b"), {"", 0, usb_off});
    CHECK(!strcmp(keys(), "") && blank(keyq()));
}

// Off while keys from the cable still wait for the shell: they go, and are
// written over. They could be `usb keys on`, typed by the computer on the cable
// behind the `usb keys off` that you typed.
static void t_usb_off_queued(void)
{
    keyboard_start();
    RUN_USB(TEXT("usb keys on\r"));
    keys_usb(false);
    CHECK(!strcmp(keys(), "") && blank(keyq()));
}

// Off in the middle of what one read brought: the rest of it is no key and no
// screen dump. Here the shell switches it off while the USB task waits for
// room in the full queue; on the Tab5 it can also be at any other moment, as
// the shell runs on the other core.
static void usb_off_once(TickType_t ticks)
{
    s_on_delay = NULL;
    keys_usb(false);
}
static void t_usb_off_mid_read(void)
{
    keyboard_start();
    char full[63];
    memset(full, 'k', sizeof(full));
    const piece_t first[] = {{full, sizeof(full), NULL}};
    run_usb(first, 1); // one slot is left: "a" fits, "b" has to wait
    s_on_delay = usb_off_once;
    RUN_USB(TEXT("ab\x14"
                 "c"));
    CHECK(s_on_delay == NULL); // it did wait
    CHECK(!strcmp(keys(), "") && blank(keyq()) && s_dumps == 0 && !strcmp(printed(), ""));
}

// Off in the middle of a dump (the computer reads it slowly): the rest stays hidden.
static void t_usb_off_during_dump(void)
{
    keyboard_start();
    s_usb_off_in_dump = true;
    RUN_USB(TEXT("\x14"));
    s_usb_off_in_dump = false;
    CHECK(s_dumps == 1);
    CHECK(!strcmp(printed(), "--- screen\n|$ ls\n--- end\n"));
}

// Pasted text: the queue holds 64 keys. When it is full the USB task waits for
// the shell to take some, and none is lost or out of order.
static char s_taken[256];
static int s_ntaken;
static void shell_takes(TickType_t ticks)
{
    key_event_t k;
    for (int i = 0; i < 10 && s_ntaken < 255 && keys_get(&k, 0); i++)
        s_taken[s_ntaken++] = (char)k.cp;
}
static void t_usb_paste(void)
{
    keyboard_start();
    char text[200];
    for (int i = 0; i < 200; i++)
        text[i] = (char)('a' + i % 26);
    piece_t script[4];
    for (int i = 0; i < 4; i++)
        script[i] = (piece_t){text + i * 50, 50, NULL};
    s_on_delay = shell_takes;
    const int64_t before = stub_now_us;
    run_usb(script, 4);
    s_on_delay = NULL;
    char all[256];
    snprintf(all, sizeof(all), "%s%s", s_taken, keys());
    CHECK(!memcmp(all, text, 200) && strlen(all) == 200);
    CHECK(keyq()->dropped == 0 && stub_now_us > before);
}

// Nobody takes them (the shell is busy): what doesn't fit is dropped, and the
// USB task goes on.
static void t_usb_paste_nobody_reads(void)
{
    keyboard_start();
    char text[100];
    for (int i = 0; i < 100; i++)
        text[i] = (char)('a' + i % 26);
    const piece_t script[] = {{text, 50, NULL}, {text + 50, 50, NULL}, TEXT("more")};
    run_usb(script, 3);
    CHECK(keyq()->dropped == 100 + 4 - 64);
    CHECK(!memcmp(keys(), text, 64));
}

/* ---- Running them ------------------------------------------------------------- */
static int run(const char *name, void (*test)(void))
{
    fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
        s_test = name;
        stub_on_delay = on_delay;
        s_out = tmpfile();
        if (!s_out || dup2(fileno(s_out), STDOUT_FILENO) < 0) abort();
        test();
        exit(s_failed != 0);
    }
    int status;
    waitpid(pid, &status, 0);
    const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    printf("%s keyboard %s\n", ok ? "ok  " : "FAIL", name);
    return !ok;
}
#define RUN(t) failed += run(#t + 2, t)

int main(void)
{
    int failed = 0;
    RUN(t_start);
    RUN(t_usb_setting);
    RUN(t_usb_setting_other);
    RUN(t_no_i2c_bus);
    RUN(t_no_i2c_device);
    RUN(t_no_usb);
    RUN(t_attach);
    RUN(t_keys);
    RUN(t_repeat);
    RUN(t_quiet_bus);
    RUN(t_events_capped);
    RUN(t_removed);
    RUN(t_lights);
    RUN(t_machine_keys);
    RUN(t_machine_keys_locked);
    RUN(t_talk_locked);
    RUN(t_lock);
    RUN(t_scrub);
    RUN(t_blank_while_waiting);
    RUN(t_lock_during_send);
    RUN(t_usb_keys);
    RUN(t_usb_dump);
    RUN(t_usb_locked);
    RUN(t_usb_locked_during_dump);
    RUN(t_usb_off);
    RUN(t_usb_off_during_esc);
    RUN(t_usb_off_queued);
    RUN(t_usb_off_mid_read);
    RUN(t_usb_off_during_dump);
    RUN(t_usb_paste);
    RUN(t_usb_paste_nobody_reads);
    printf(failed ? "%d test(s) of keyboard.c failed\n" : "keyboard.c: all tests passed\n", failed);
    return failed != 0;
}
