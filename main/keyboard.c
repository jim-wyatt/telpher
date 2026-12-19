/*
 * Where keys come from.
 *
 * I2C is a two-wire bus (data SDA, clock SCL) on which a processor talks to
 * small chips, each with its own address. A GPIO is one of the processor's
 * pins, here used as an input that the keyboard pulls low when it has news.
 *
 * 1. The Tab5 Keyboard: an STM32 behind its own I2C bus (SDA GPIO0, SCL
 *    GPIO1, address 0x6D) with an interrupt line (GPIO50, low = events
 *    waiting). Read in "normal" mode: one byte per press or release,
 *    bit 7 = pressed, bits 6-4 = row, bits 3-0 = column. keymap.c turns those
 *    into characters. It can be attached and removed while running.
 *
 * 2. USB serial: whatever you type in `idf.py monitor` goes to the same
 *    place, so Telpher can be used (and tested) without the keyboard.
 *    The byte Ctrl+T (in the monitor: Ctrl+T twice) prints the screen's text.
 *
 * Both end up in a FreeRTOS queue (a fixed number of slots that one task puts
 * items into and another takes them out of, waiting if it is empty). shell.c
 * and ssh.c take keys from it with keys_get(); while the Tab5 is locked, keys
 * go to a second queue that only the lock screen reads. In
 * docs/how-it-works.md this is `main/keyboard.c` and the section "Keyboard".
 */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "keymap.h"

static const char *TAG = "keyboard";

#define KB_ADDR    0x6D
#define KB_SDA     0
#define KB_SCL     1
#define KB_INT     50
#define REG_INT_STATUS 0x01   // write 0: release the interrupt line
#define REG_EVENTS     0x02   // how many are waiting; write 0: drop them
#define REG_MODE       0x10   // 0 normal, 1 HID, 2 characters
#define REG_RGB_MODE   0x11   // 0 automatic, 1 ours
#define REG_KEY        0x20   // next event, 0xFF if none
#define REG_RGB        0x60   // left light B G R, unused, right light B G R
#define REG_VERSION    0xFE

static QueueHandle_t s_queue, s_lock_queue; // 64 and 32 keys
static i2c_master_dev_handle_t s_dev;
// volatile: written by one task and read by others, so the compiler must not
// keep a copy in a register.
static volatile bool s_present;
static volatile bool s_locked;           // the lock screen has the keys
static volatile bool s_usb_on = true;    // keys and screen dump over USB
static volatile uint32_t s_last_key_ms;

// Milliseconds since the start (esp_timer counts microseconds).
static uint32_t now_ms(void) { return esp_timer_get_time() / 1000; }

// Read or write one register of the keyboard, waiting at most 20 ms for an answer.
static esp_err_t rd(uint8_t reg, uint8_t *v) { return i2c_master_transmit_receive(s_dev, &reg, 1, v, 1, 20); }
static esp_err_t wr(uint8_t reg, uint8_t v) { return i2c_master_transmit(s_dev, (uint8_t[]){reg, v}, 2, 20); }

// Hand on one key. The last argument of xQueueSend(), 0, means: don't wait
// when the queue is full, drop the key. Better than stopping this task.
static void push(const key_event_t *k)
{
    s_last_key_ms = now_ms(); // any key counts as somebody being there, also scrolling
    switch (k->code) { // keys for the machine itself work everywhere, also during a session
    case KEY_SCROLL_UP:    term_scroll(5); return;
    case KEY_SCROLL_DOWN:  term_scroll(-5); return;
    case KEY_FONT_BIGGER:  screen_font_step(1); return;
    case KEY_FONT_SMALLER: screen_font_step(-1); return;
    case KEY_BRIGHTER:     screen_brightness(10); return;
    case KEY_DIMMER:       screen_brightness(-10); return;
    default:
        // Locked: only the lock screen gets keys, never the console or a session
        xQueueSend(s_locked ? s_lock_queue : s_queue, k, 0);
    }
}

// pdMS_TO_TICKS: FreeRTOS counts time in ticks, 1 ms each here
// (CONFIG_FREERTOS_HZ in sdkconfig.defaults).
bool keys_get(key_event_t *k, uint32_t timeout_ms)
{
    return xQueueReceive(s_queue, k, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

bool keyboard_present(void) { return s_present; }

uint32_t keys_idle_ms(void) { return now_ms() - s_last_key_ms; }

// A queue forgets keys by moving its read position, not by clearing them: what
// somebody typed (a passphrase, say) would stay in its memory until it is
// written over. Filling it once does that.
static void scrub(QueueHandle_t q, int slots)
{
    const key_event_t blank = {0};
    xQueueReset(q);
    for (int i = 0; i < slots; i++) xQueueSend(q, &blank, 0);
    xQueueReset(q);
}

void keys_scrub(void)
{
    scrub(s_queue, 64);
    scrub(s_lock_queue, 32);
}

void keys_lock(bool on)
{
    if (on) {
        s_locked = true; // from now on keys go to the lock screen
        scrub(s_queue, 64); // what was typed ahead must not reach a session after the unlock
    } else {
        s_last_key_ms = now_ms(); // the passphrase was typed just now
        s_locked = false;
        scrub(s_lock_queue, 32);
    }
}

bool keys_get_locked(key_event_t *k, uint32_t timeout_ms)
{
    return xQueueReceive(s_lock_queue, k, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

bool keys_usb_on(void) { return s_usb_on; }

void keys_usb(bool on)
{
    s_usb_on = on;
    setting_set(MY_SETTINGS, "usb_keys", on ? NULL : "off");
}

// The left light shows Shift (blue) and Caps Lock (purple), the right one is
// orange while a program on the server asks for you (term_attention()).
static void show_lights(shift_state_t s, bool wanted)
{
    const uint8_t blue = s == SHIFT_OFF ? 0 : 255, red = s == SHIFT_LOCK ? 255 : 0;
    const uint8_t w = wanted ? 1 : 0;
    i2c_master_transmit(s_dev, (uint8_t[]){REG_RGB, blue, 0, red, 0, 0, w * 40, w * 255}, 8, 20);
}

// Look for the keyboard and set it up: raw key events, our own control of the
// lights, nothing left over from before. False: no keyboard answers.
static bool attach(void)
{
    uint8_t version;
    if (rd(REG_VERSION, &version) != ESP_OK) return false;
    wr(REG_MODE, 0);
    wr(REG_RGB_MODE, 1);
    i2c_master_transmit(s_dev, (uint8_t[]){REG_RGB, 0, 0, 0, 0, 0, 0, 0}, 8, 20);
    wr(REG_EVENTS, 0);
    wr(REG_INT_STATUS, 0);
    ESP_LOGI(TAG, "Tab5 Keyboard attached, firmware %u", version);
    return true;
}

// The keyboard's task: every 5 ms while a keyboard is there, once a second
// while not. Reading only when the interrupt line is low keeps the bus quiet.
// The line is checked each round ("polled"), not used as an interrupt (a
// signal that makes the processor drop what it does and run a handler at once).
static void keyboard_task(void *arg)
{
    int errors = 0;
    uint32_t next_look = 0;
    shift_state_t shown = SHIFT_OFF;
    bool shown_wanted = false;
    for (;; vTaskDelay(pdMS_TO_TICKS(s_present ? 5 : 1000))) {
        if (!s_present) {
            s_present = attach(); // which also puts both lights out
            errors = 0;
            shown = SHIFT_OFF;
            shown_wanted = false;
            continue;
        }
        key_event_t k;
        // Ask the keyboard when its interrupt line is low, and now and then
        // anyway, to notice when it has been taken off.
        if (gpio_get_level(KB_INT) == 0 || now_ms() >= next_look) {
            next_look = now_ms() + 250;
            uint8_t n = 0, ev;
            bool ok = rd(REG_EVENTS, &n) == ESP_OK;
            for (n = n > 32 ? 32 : n; ok && n > 0; n--) {
                ok = rd(REG_KEY, &ev) == ESP_OK;
                if (!ok || ev == 0xff) break;
                if (keymap_event(ev >> 4 & 7, ev & 15, ev & 0x80, now_ms(), &k)) push(&k);
            }
            ok = ok && wr(REG_INT_STATUS, 0) == ESP_OK;
            errors = ok ? 0 : errors + 1;
            if (errors == 1) keymap_release_all(); // we may have missed a release: no key may stay down
            if (errors >= 4) {
                ESP_LOGI(TAG, "Tab5 Keyboard removed");
                s_present = false;
                keymap_release_all();
                continue;
            }
        }
        if (!errors && keymap_repeat(now_ms(), &k)) push(&k);
        // The lights are written only when they change: term_attention()
        // changes at most once a second, however much a server sends.
        const bool wanted = term_attention(now_ms());
        if (keymap_shift() != shown || wanted != shown_wanted) {
            shown = keymap_shift();
            shown_wanted = wanted;
            show_lights(shown, wanted);
        }
    }
}

/* ---- USB serial ------------------------------------------------------------ */
static void print_line(const char *line, void *arg) { printf("|%s\n", line); }

static void wipe(uint8_t *p, int n) // a plain memset() at the end would be optimised away
{
    for (volatile uint8_t *v = p; n-- > 0;) *v++ = 0;
}

// Bytes from USB serial -> keys. A terminal program on the computer sends
// cursor keys and the like as escape sequences (ESC [ A for Up); this undoes
// that. An ESC on its own is the Esc key once 30 ms pass without more.
static void serial_task(void *arg)
{
    uint8_t b[64];
    int esc = 0;                 // 1: after ESC, 2: after ESC [ or ESC O
    uint32_t num = 0, mod = 0;   // ESC [ num ; mod letter
    bool second = false;
    bool after_cr = false;       // a sender of CR LF would otherwise press Enter twice
    for (;;) {
        const int n = usb_serial_jtag_read_bytes(b, sizeof(b), esc == 1 ? pdMS_TO_TICKS(30) : portMAX_DELAY);
        if (n == 0 && esc == 1) { // a lone ESC
            push(&(key_event_t){.code = KEY_ESC});
            esc = 0;
        }
        if (!s_usb_on) { // read and thrown away: the buffer must not fill up, but nothing comes of it
            esc = 0;
            wipe(b, n);
            continue;
        }
        for (int i = 0; i < n; i++) {
            const uint8_t c = b[i];
            key_event_t k = {0};
            const bool lf_of_crlf = c == '\n' && after_cr;
            after_cr = c == '\r' && esc == 0;
            if (lf_of_crlf) continue;
            if (esc == 1) {
                if (c == '[' || c == 'O') { esc = 2; num = mod = 0; second = false; continue; }
                esc = 0;
                k = c == '\r' ? (key_event_t){.code = KEY_ENTER, .mods = MOD_ALT} : (key_event_t){.code = KEY_CHAR, .cp = c, .mods = MOD_ALT};
            } else if (esc == 2) {
                if (c >= '0' && c <= '9') { uint32_t *v = second ? &mod : &num; *v = (*v * 10 + c - '0') % 1000; continue; }
                if (c == ';') { second = true; continue; }
                esc = 0;
                k.code = c == 'A' ? KEY_UP : c == 'B' ? KEY_DOWN : c == 'C' ? KEY_RIGHT : c == 'D' ? KEY_LEFT : c == 'H' ? KEY_HOME
                       : c == 'F' ? KEY_END : c == '~' && num == 3 ? KEY_DEL : c == '~' && num == 5 ? KEY_PGUP : c == '~' && num == 6 ? KEY_PGDN : KEY_NONE;
                if (mod > 1) k.mods = (mod - 1) & (MOD_SHIFT | MOD_ALT | MOD_CTRL); // the same bits as ours
            } else if (c == 0x1b) { esc = 1; continue; }
            else if (c == '\r' || c == '\n') k.code = KEY_ENTER;
            else if (c == '\t') k.code = KEY_TAB;
            else if (c == 0x7f || c == 8) k.code = KEY_BACKSPACE;
            else if (c == 0x14) { // the screen as text: not while it is locked, that would show what the lock hides
                if (!s_locked) {
                    static char bar[320];
                    screen_status_text(bar, sizeof(bar));
                    printf("--- screen\n");
                    term_dump_text(print_line, NULL);
                    printf("--- status %s\n--- end\n", bar);
                    fflush(stdout);
                }
                continue;
            }
            else if (c < 0x20) k = (key_event_t){.code = KEY_CHAR, .cp = c ? c + '`' : ' ', .mods = MOD_CTRL};
            else if (c < 0x7f) k = (key_event_t){.code = KEY_CHAR, .cp = c};
            if (c >= 0x1c && c < 0x20 && k.mods == MOD_CTRL) k.cp = c + '@'; // Ctrl+\ ] ^ _
            if (k.code == KEY_NONE) continue;
            if (uxQueueSpacesAvailable(s_queue) == 0) vTaskDelay(pdMS_TO_TICKS(50)); // pasted text: let it drain
            push(&k);
        }
        wipe(b, n); // it may have been a passphrase
    }
}

// Create the queues and start both tasks: the keyboard's (priority 7, so a key
// is read even while the shell is busy) and the USB serial one (5).
void keyboard_start(void)
{
    s_queue = xQueueCreate(64, sizeof(key_event_t));
    s_lock_queue = xQueueCreate(32, sizeof(key_event_t));
    s_last_key_ms = now_ms();
    char usb[8];
    s_usb_on = !(setting_get(MY_SETTINGS, "usb_keys", usb, sizeof(usb)) && !strcmp(usb, "off"));
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0, // the BSP uses port 1 for the internal bus
        .sda_io_num = KB_SDA, .scl_io_num = KB_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = true,
    };
    const i2c_device_config_t dev_cfg = {.device_address = KB_ADDR, .scl_speed_hz = 400000};
    const gpio_config_t int_cfg = {.pin_bit_mask = 1ULL << KB_INT, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    i2c_master_bus_handle_t bus;
    gpio_config(&int_cfg);
    esp_log_level_set("i2c.master", ESP_LOG_NONE); // "no answer" is normal while no keyboard is attached
    if (i2c_new_master_bus(&bus_cfg, &bus) == ESP_OK && i2c_master_bus_add_device(bus, &dev_cfg, &s_dev) == ESP_OK) {
        xTaskCreate(keyboard_task, "keyboard", 4096, NULL, 7, NULL);
    } else {
        ESP_LOGE(TAG, "Could not open the keyboard's I2C bus");
    }
    usb_serial_jtag_driver_config_t usb_cfg = {.tx_buffer_size = 4096, .rx_buffer_size = 1024};
    if (usb_serial_jtag_driver_install(&usb_cfg) == ESP_OK) xTaskCreate(serial_task, "serial", 4096, NULL, 5, NULL);
}
