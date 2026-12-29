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
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "keymap.h"
#include "usbkeys.h"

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
// Held while a key chooses its queue and goes in (push()), and while the lock
// switches queues and wipes one (keys_lock()). See push() for why.
static SemaphoreHandle_t s_route;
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
// usb: it came over the cable, so it is dropped once typing over USB is off.
static void push(const key_event_t *k, bool usb)
{
    if (usb && !s_usb_on) return;
    s_last_key_ms = now_ms(); // any key counts as somebody being there, also scrolling
    switch (k->code) { // keys for the machine itself work everywhere, also during a session
    // Scrolling not while locked: in a program that reads the mouse it sends
    // wheel turns to the session.
    case KEY_SCROLL_UP:
        if (!s_locked) term_scroll(5);
        return;
    case KEY_SCROLL_DOWN:
        if (!s_locked) term_scroll(-5);
        return;
    case KEY_FONT_BIGGER:  screen_font_step(1, NULL); return;
    case KEY_FONT_SMALLER: screen_font_step(-1, NULL); return;
    case KEY_BRIGHTER:     screen_brightness(10); return;
    case KEY_DIMMER:       screen_brightness(-10); return;
    default:
        // Locked: only the lock screen gets keys, never the console or a session.
        // Choosing the queue and sending to it are two steps, and this task and
        // the lock task can run on different cores at once. Without the mutex
        // the lock could switch and wipe the console's queue in between, and the
        // key would land there after the wipe: the shell would get it behind
        // the lock screen. The same at the unlock: it would stay in the lock
        // screen's queue, the first letter of the next passphrase. The send
        // never waits (0), so the mutex is held only for a moment.
        // The same for USB switched off (keys_usb()): a key from the cable that
        // got past the look above lands before the wipe there, not after it.
        xSemaphoreTake(s_route, portMAX_DELAY);
        if (!usb || s_usb_on) xQueueSend(s_locked ? s_lock_queue : s_queue, k, 0);
        xSemaphoreGive(s_route);
    }
}

// pdMS_TO_TICKS: FreeRTOS counts time in ticks, 1 ms each here
// (CONFIG_FREERTOS_HZ in sdkconfig.defaults).
// The blank keys of a scrub (below) are no keys. A reader that waits while a
// queue is wiped wakes on the first of them, as the shell waits at a higher
// priority than the lock task that wipes: it would take the lock for a key
// press, stop `auto` waiting to connect again, or clear a session's "needs
// you" mark. So blanks are skipped, and the wait goes on for the rest of its time.
static bool receive(QueueHandle_t q, key_event_t *k, uint32_t timeout_ms)
{
    const TickType_t start = xTaskGetTickCount(), ticks = pdMS_TO_TICKS(timeout_ms);
    for (;;) {
        const TickType_t gone = xTaskGetTickCount() - start;
        if (xQueueReceive(q, k, gone < ticks ? ticks - gone : 0) != pdTRUE) return false;
        if (k->code != KEY_NONE) return true;
    }
}

bool keys_get(key_event_t *k, uint32_t timeout_ms)
{
    return receive(s_queue, k, timeout_ms);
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
    // No key may go in between the switch and the wipe (push())
    xSemaphoreTake(s_route, portMAX_DELAY);
    if (on) {
        s_locked = true; // from now on keys go to the lock screen
        scrub(s_queue, 64); // what was typed ahead must not reach a session after the unlock
    } else {
        s_last_key_ms = now_ms(); // the passphrase was typed just now
        s_locked = false;
        scrub(s_lock_queue, 32);
    }
    xSemaphoreGive(s_route);
}

bool keys_locked(void)
{
    return s_locked;
}

bool keys_get_locked(key_event_t *k, uint32_t timeout_ms)
{
    return receive(s_lock_queue, k, timeout_ms);
}

bool keys_usb_on(void) { return s_usb_on; }

// Off: keys from the cable that are still waiting go too. Otherwise a computer
// on it could have typed `usb keys on` behind the `usb keys off` that you typed,
// and the shell would run it next. Keys typed ahead on the keyboard go with them.
bool keys_usb(bool on)
{
    xSemaphoreTake(s_route, portMAX_DELAY); // no key goes in between (push())
    s_usb_on = on;
    if (!on) scrub(s_queue, 64);
    xSemaphoreGive(s_route);
    return setting_set(MY_SETTINGS, "usb_keys", on ? NULL : "off");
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
                if (keymap_event(ev >> 4 & 7, ev & 15, ev & 0x80, now_ms(), &k)) push(&k, false);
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
        if (!errors && keymap_repeat(now_ms(), &k)) push(&k, false);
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
// May the computer on the cable read the screen? Not while it is locked (that
// would show what the lock hides), and not with typing over USB off.
static bool may_dump(void)
{
    return !s_locked && s_usb_on;
}

// One row of the screen dump. The computer on the cable decides how fast it
// goes, so the lock can come on, or USB go off, in the middle of it: look again
// for each row. The row was read before this look, so it is from before.
static void print_line(const char *line, void *arg)
{
    if (may_dump()) printf("|%s\n", line);
}

static void wipe(uint8_t *p, int n) // a plain memset() at the end would be optimised away
{
    for (volatile uint8_t *v = p; n-- > 0;) *v++ = 0;
}

// Bytes from USB serial -> keys: usbkeys.c turns them into keys, this reads
// them and passes the keys on. An ESC on its own is the Esc key once 30 ms
// pass without more.
static void serial_task(void *arg)
{
    uint8_t b[64];
    usbkeys_t u = {0};
    for (;;) {
        const int n = usb_serial_jtag_read_bytes(b, sizeof(b),
                                                 u.esc == 1 ? pdMS_TO_TICKS(30) : portMAX_DELAY);
        key_event_t k;
        // Off: read and thrown away (the buffer must not fill up), but nothing comes of it, also
        // not an ESC that was still waiting for its 30 ms when typing over USB was switched off.
        if (!s_usb_on) {
            u.esc = 0;
            wipe(b, n);
            continue;
        }
        if (n == 0 && usbkeys_quiet(&u, &k)) push(&k, true); // a lone ESC
        // s_usb_on is looked at again for each byte: switched off in the middle
        // of what was read, the rest is no key and no screen dump either.
        for (int i = 0; i < n && s_usb_on; i++) {
            const usbkeys_result_t r = usbkeys_byte(&u, b[i], &k);
            // Ctrl+T: the screen as text
            if (r == USBKEYS_DUMP) {
                if (may_dump()) {
                    static char bar[320];
                    screen_status_text(bar, sizeof(bar));
                    printf("--- screen\n");
                    term_dump_text(print_line, NULL);
                    if (may_dump()) printf("--- status %s\n", bar);
                    printf("--- end\n");
                    fflush(stdout);
                }
                continue;
            }
            if (r != USBKEYS_KEY) continue;
            if (uxQueueSpacesAvailable(s_queue) == 0) vTaskDelay(pdMS_TO_TICKS(50)); // pasted text: let it drain
            push(&k, true);
        }
        wipe(b, n); // it may have been a passphrase
    }
}

// Create the queues and start both tasks: the keyboard's (priority 7, so a key
// is read even while the shell is busy) and the USB serial one (5).
void keyboard_start(void)
{
    s_route = xSemaphoreCreateMutex();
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
