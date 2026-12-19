/*
 * Battery, clock and saved settings.
 *
 * The parts of the Tab5 that are not screen, keyboard or Wi-Fi: app.h lists
 * what this file offers. main.c calls board_init() first of all. The battery
 * is measured by the INA226 chip (components/ina226), the time is kept by the
 * RX8130 clock chip (components/rx8130), and both sit on the board's internal
 * I2C bus, which M5Stack's board support package ("bsp/m5stack_tab5.h", a
 * downloaded component) sets up. Settings are used by most other files:
 * shell.c (saved hosts), net.c (Wi-Fi networks), vault.c (keys), ...
 * In docs/how-it-works.md this is the `main/board.c` line of the table.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "app.h"
#include "battery_rule.h"
#include "bsp/m5stack_tab5.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ina226.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "rx8130.h"

static const char *TAG = "board";

static rx8130_handle_t s_rtc;
static ina226_handle_t s_ina;
static esp_io_expander_handle_t s_exp1;

/* ---- Settings ---------------------------------------------------------------- */
// NVS ("non-volatile storage") is ESP-IDF's key-value store in its own area of
// the flash chip, so values survive a restart and a power cut. Values sit in
// namespaces (a group name of up to 15 characters, here "ns"); each is opened,
// read or written, committed and closed. All our settings are strings.
bool setting_get(const char *ns, const char *key, char *out, size_t cap)
{
    nvs_handle_t h;
    out[0] = '\0';
    if (nvs_open(ns, NVS_READONLY, &h) != ESP_OK) return false;
    const esp_err_t err = nvs_get_str(h, key, out, &cap);
    nvs_close(h);
    if (err != ESP_OK) out[0] = '\0';
    return err == ESP_OK;
}

bool setting_exists(const char *ns, const char *key)
{
    nvs_handle_t h;
    size_t n = 0;
    const esp_err_t open = nvs_open(ns, NVS_READONLY, &h);
    if (open == ESP_ERR_NVS_NOT_FOUND) return false; // not even the namespace
    if (open != ESP_OK) return true;                 // flash trouble: not the same as "no"
    const esp_err_t err = nvs_get_str(h, key, NULL, &n); // only asks how long
    nvs_close(h);
    return err != ESP_ERR_NVS_NOT_FOUND;
}

// Why the last setting that could not be saved wasn't. Any task may save, so
// this can be another task's failure; it is nearly always the same one, full.
static volatile esp_err_t s_not_saved = ESP_FAIL;

bool setting_set(const char *ns, const char *key, const char *value)
{
    nvs_handle_t h;
    // PURGE: overwrite the old value. Otherwise it is only marked as deleted, and
    // a key or password stays readable in the flash for a long time. Opening
    // can fail for want of room too: a new group takes an entry of its own.
    esp_err_t err = nvs_open(ns, NVS_READWRITE_PURGE, &h);
    if (err == ESP_OK) {
        err = value ? nvs_set_str(h, key, value) : nvs_erase_key(h, key);
        if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err == ESP_OK) return true;
    ESP_LOGE(TAG, "Saving %s/%s: %s", ns, key, esp_err_to_name(err));
    s_not_saved = err;
    return false;
}

// NVS says why it refused, but in its own codes: these are the cases a person
// can do something about. Names are ours and values are checked before they
// get here, so "too long" means a mistake in the app.
const char *setting_not_saved(void)
{
    const esp_err_t e = s_not_saved;
    const bool too_long = e == ESP_ERR_NVS_KEY_TOO_LONG || e == ESP_ERR_NVS_INVALID_NAME ||
                          e == ESP_ERR_NVS_VALUE_TOO_LONG;
    if (e == ESP_ERR_NVS_NOT_ENOUGH_SPACE)
        return "Could not save that: the settings memory is full (see troubleshooting).";
    if (too_long) return "Could not save that: it is too long.";
    return "Could not save that: the settings memory failed (see the serial log).";
}

void setting_purge(const char *ns)
{
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READWRITE_PURGE, &h) != ESP_OK) return;
    esp_err_t err = nvs_purge_all(h);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) ESP_LOGE(TAG, "Purging %s: %s", ns, esp_err_to_name(err));
}

bool setting_clear(const char *ns)
{
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READWRITE_PURGE, &h) != ESP_OK) return false;
    esp_err_t err = nvs_erase_all(h);
    if (err == ESP_OK) err = nvs_purge_all(h); // erased is not yet overwritten
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) ESP_LOGE(TAG, "Clearing %s: %s", ns, esp_err_to_name(err));
    return err == ESP_OK;
}

// NVS keeps one page of the settings memory empty, to tidy up into: it can't
// hold settings, so it isn't counted. A page has 126 entries of 32 bytes.
#define NVS_PAGE_ENTRIES 126

bool setting_room(int *used, int *total)
{
    nvs_stats_t s;
    if (nvs_get_stats(NULL, &s) != ESP_OK || s.total_entries <= NVS_PAGE_ENTRIES) return false;
    *used = (int)s.used_entries;
    *total = (int)(s.total_entries - NVS_PAGE_ENTRIES);
    return true;
}

// Numbers are stored as text, like every other setting.
int setting_get_int(const char *key, int fallback)
{
    char t[16];
    return setting_get(MY_SETTINGS, key, t, sizeof(t)) ? atoi(t) : fallback;
}

bool setting_set_int(const char *key, int value)
{
    char t[16];
    snprintf(t, sizeof(t), "%d", value);
    return setting_set(MY_SETTINGS, key, t);
}

// Values longer than 159 characters are skipped: setting_get() can't read them
// into this buffer. The longest we save are ssh.c's pins with a host name of 64.
void setting_each(const char *ns, void (*fn)(const char *, const char *))
{
    nvs_iterator_t it = NULL;
    for (esp_err_t e = nvs_entry_find(NVS_DEFAULT_PART_NAME, ns, NVS_TYPE_STR, &it); e == ESP_OK; e = nvs_entry_next(&it)) {
        nvs_entry_info_t info;
        char value[160];
        nvs_entry_info(it, &info);
        if (setting_get(ns, info.key, value, sizeof(value))) fn(info.key, value);
    }
    nvs_release_iterator(it);
}

/* ---- Charger and Wi-Fi power (expander 0x44) ----------------------------------- */
// The ESP32-P4 has too few pins for everything on the board, so some switches
// hang on I/O expanders: small I2C chips with 8 pins each that can be read or
// set like the chip's own GPIO (general-purpose input/output) pins.
static void set_output(uint32_t pin, bool level)
{
    esp_io_expander_set_dir(s_exp1, pin, IO_EXPANDER_OUTPUT);
    esp_io_expander_set_level(s_exp1, pin, level);
    esp_io_expander_set_output_mode(s_exp1, pin, IO_EXPANDER_OUTPUT_MODE_PUSH_PULL);
}

static void charger_init(void)
{
    s_exp1 = bsp_io_expander1_init(); // resets the chip: the charger and Wi-Fi go off
    if (!s_exp1) return;
    esp_io_expander_set_dir(s_exp1, IO_EXPANDER_PIN_NUM_6 | IO_EXPANDER_PIN_NUM_1 | IO_EXPANDER_PIN_NUM_2, IO_EXPANDER_INPUT);
    set_output(IO_EXPANDER_PIN_NUM_4, 0);  // power-off pulse: keep low
    set_output(IO_EXPANDER_PIN_NUM_5, 0);  // quick charge on
    vTaskDelay(pdMS_TO_TICKS(50));
    set_output(IO_EXPANDER_PIN_NUM_7, 1);  // charger on
}

// Called by screen.c for the status bar. valid is false when there is no
// battery, or the INA226 could not be read.
battery_t board_battery(void)
{
    battery_t b = {0};
    if (!s_ina || ina226_read_bus_voltage(s_ina, &b.volts) != ESP_OK || ina226_read_current(s_ina, &b.amps) != ESP_OK) return b;
    uint32_t level = 0;
    b.usb = s_exp1 && esp_io_expander_get_level(s_exp1, IO_EXPANDER_PIN_NUM_6, &level) == ESP_OK && level;
    // what the last reading said: battery_charging() keeps the "+" from flickering
    static bool s_charging;
    b.valid = b.volts > BATTERY_NONE_V;
    // charging current reads negative
    b.charging = s_charging = battery_charging(s_charging, b.usb, b.amps);
    b.percent = battery_percent(b.volts, b.amps, b.usb);
    return b;
}

/* ---- Clock ------------------------------------------------------------------------ */
// The system clock (what time() reads) always counts UTC, and so does the
// clock chip. TZ only changes how localtime() shows it. The time zone is a POSIX
// TZ string such as "UTC0" (see Kconfig.projbuild for the default).
bool board_set_tz(const char *tz)
{
    setenv("TZ", tz, 1);
    tzset();
    return setting_set(MY_SETTINGS, "tz", tz);
}

void board_clock_from_network(void)
{
    if (s_rtc) rx8130_sync_rtc_from_system(s_rtc);
}

// The ESP32-P4 forgets the time at every reset; the RX8130 keeps it on its own
// battery. Take it from there if it is valid, otherwise the clock stays at 1970
// until net.c gets the time from the network.
static void clock_init(void)
{
    char tz[64];
    if (!setting_get(MY_SETTINGS, "tz", tz, sizeof(tz))) snprintf(tz, sizeof(tz), "%s", CONFIG_TELPHER_TZ);
    setenv("TZ", tz, 1);
    tzset();
    if (rx8130_new(bsp_i2c_get_handle(), RX8130_I2C_ADDRESS, &s_rtc) != ESP_OK) { s_rtc = NULL; return; }
    rx8130_enable_backup(s_rtc);
    rx8130_disable_interrupts(s_rtc);
    bool valid = false;
    if (rx8130_time_is_valid(s_rtc, &valid) == ESP_OK && valid) rx8130_sync_system_from_rtc(s_rtc);
}

// The console starts later than NVS: it says so then.
static bool s_settings_reset;
bool board_settings_were_reset(void) { return s_settings_reset; }

// Unused stack of each task, to see on the board how close any comes. Needs
// the trace facility (on already, for the task list).
// A FreeRTOS task is a thread with its own stack of a fixed size, chosen when
// it is created (xTaskCreate). There is no virtual memory behind it: a task
// that uses more than that writes over other memory and crashes the board.
// The "high water mark" is the least free stack the task ever had.
void board_log_stacks(const char *when)
{
    const UBaseType_t cap = uxTaskGetNumberOfTasks() + 4;
    TaskStatus_t *t = malloc(cap * sizeof(*t)); // not on the stack: this runs in small tasks
    if (!t) return;
    const UBaseType_t n = uxTaskGetSystemState(t, cap, NULL);
    char line[160];
    int len = 0;
    for (UBaseType_t i = 0; i < n; i++) {
        // several lines rather than one cut short: the tasks at the end matter as much
        if (len > (int)sizeof(line) - 40) { ESP_LOGI("stack", "%s", line); len = 0; }
        // when cut short: a header that filled the line would leave len past its end
        if (!len) len = snprintf(line, sizeof(line), "Stack never used (bytes), %.40s:", when);
        len += snprintf(line + len, sizeof(line) - len, " %.16s=%u", t[i].pcTaskName, (unsigned)t[i].usStackHighWaterMark * (unsigned)sizeof(StackType_t));
    }
    if (len) ESP_LOGI("stack", "%s", line);
    free(t);
}

// esp_err_t is ESP-IDF's error code (ESP_OK is 0). ESP_ERROR_CHECK() stops
// the board with a message and a restart if it is not ESP_OK: used here for
// what nothing can work without.
void board_init(void)
{
    // The two errors mean the NVS area is full or was written by a newer NVS
    // version: it can only be erased. Anything else is a real fault.
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW("board", "The settings memory could not be used (%s): erased, all settings are gone", esp_err_to_name(err));
        s_settings_reset = true;
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    ESP_ERROR_CHECK(bsp_i2c_init());
    clock_init();
    charger_init();
    const ina226_config_t cfg = INA226_TAB5_CONFIG();
    if (ina226_new(bsp_i2c_get_handle(), INA226_TAB5_ADDRESS, &cfg, &s_ina) != ESP_OK) s_ina = NULL;
}
