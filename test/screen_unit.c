/*
 * PC test of main/screen.c: starting the panel, the drawing task, the lock
 * screen, the status bar, the flip, fonts and brightness. Run by test/run.sh
 * (unit mode).
 *
 * screen.c is built unchanged, as on the Tab5, with the real render.c (how a
 * cell becomes pixels), statusbar.c (what the bottom row shows) and the three
 * fonts of main/fonts, built in the way the firmware has them (see FONTS
 * below). The headers in test/stubs stand in for ESP-IDF and the board
 * support; this file fakes the panel (a frame buffer in memory, the cache push
 * that makes drawing visible, the backlight), the terminal (a grid of text the
 * test sets), the saved settings and what the status bar asks the other files.
 *
 * The drawing task runs here as a function: each pause (xTaskDelayUntil) is one
 * round, and after the rounds a test asked for, a jump (longjmp) ends it. After
 * every round the test checks that each frame-buffer line that changed was
 * pushed out of the cache: a line that wasn't would stay old on the glass.
 *
 * What matters most: while the lock screen is up, nothing of the session gets
 * onto the glass, whatever the terminal holds (only the "needs you" mark may
 * show); a flipped screen is the same picture turned by 180 degrees, and what
 * changed is still pushed out; brightness stays within 5..100 %, whatever was
 * saved, and the lock screen dims it without changing what was saved; the
 * status bar's text copy is always a whole string, however small
 * the buffer, and is only touched under its lock.
 *
 * Each test runs in a process of its own (fork): screen.c keeps its state in
 * static variables that only a restart of the Tab5 would clear.
 */
#define _GNU_SOURCE
#include <sanitizer/lsan_interface.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "bsp/m5stack_tab5.h"
#include "esp_cache.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "hal/mipi_dsi_brg_ll.h"
#include "keymap.h"
#include "render.h"
#include "statusbar.h"
#include "stubs.h"
#include "update.h"
#include "vault.h"
#include "vpn.h"

// The firmware has the fonts built in (EMBED_FILES in main/CMakeLists.txt),
// under symbols named after the files; screen.c asks for those names. Here the
// assembler puts the same files under the same names. FONT_DIR comes from
// test/run.sh.
#define FONT(name)                                                 \
    ".balign 4\n.global _binary_" name "_bin_start\n_binary_" name \
    "_bin_start:\n.incbin \"" FONT_DIR "/" name ".bin\"\n"
__asm__(".section .rodata\n" FONT("term10x20") FONT("term12x24") FONT("term16x32") ".previous\n");

/* ---- Checks ------------------------------------------------------------------ */
static const char *s_test;
static int s_failed;
static void check(const char *what, bool ok, int line)
{
    if (ok) return;
    printf("     %s, line %d: %s\n", s_test, line, what);
    s_failed++;
}
#define CHECK(c) check(#c, (c), __LINE__)

static char s_log[1 << 13];
static size_t s_log_len;
static void on_log(const char *tag, const char *line)
{
    const int n = snprintf(s_log + s_log_len, sizeof(s_log) - s_log_len, "%s: %s\n", tag, line);
    if (n > 0 && (size_t)n < sizeof(s_log) - s_log_len) s_log_len += (size_t)n;
}

/* ---- The panel ------------------------------------------------------------------ */
#define FB_PIXELS (PANEL_W * PANEL_H)
static uint16_t *s_fb, *s_prev; // the frame buffer, and as it was after the last check
static bool s_st7121, s_display_fails, s_fb_fails;
static uint32_t s_lane_mbps;
static int s_features, s_panel_on, s_brightness = -1, s_brightness_sets;
dsi_brg_dev_t MIPI_DSI_BRIDGE = {.dpi_rsv_dpi_data.val = 0x3fff}; // the chip's default: cyan
static struct esp_lcd_panel_t {
    int dummy;
} s_panel;

esp_err_t bsp_feature_enable(bsp_feature_t feature, bool enable)
{
    CHECK(enable);
    s_features |= 1 << feature;
    return ESP_OK;
}
static struct i2c_master_bus_t *const BUS = (void *)0x100;
i2c_master_bus_handle_t bsp_i2c_get_handle(void)
{
    return BUS;
}
esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus, uint16_t address, int timeout_ms)
{
    CHECK(bus == BUS && address == 0x28);
    CHECK(s_features & (1 << BSP_FEATURE_LCD)); // it answers only once the LCD is out of reset
    return s_st7121 ? ESP_OK : ESP_ERR_NOT_FOUND;
}
esp_err_t bsp_display_new(const bsp_display_config_t *cfg, esp_lcd_panel_handle_t *panel,
                          esp_lcd_panel_io_handle_t *io)
{
    s_lane_mbps = cfg->dsi_bus.lane_bit_rate_mbps;
    if (s_display_fails) return ESP_FAIL;
    *panel = &s_panel;
    *io = NULL;
    return ESP_OK;
}
esp_err_t esp_lcd_dpi_panel_get_frame_buffer(esp_lcd_panel_handle_t panel, uint32_t n, void **fb0,
                                             ...)
{
    CHECK(panel == &s_panel && n == 1);
    if (s_fb_fails) return ESP_FAIL;
    *fb0 = s_fb;
    return ESP_OK;
}
esp_err_t esp_lcd_panel_disp_on_off(esp_lcd_panel_handle_t panel, bool on)
{
    CHECK(panel == &s_panel && on);
    s_panel_on++;
    return ESP_OK;
}
esp_err_t bsp_display_brightness_set(int percent)
{
    s_brightness = percent;
    s_brightness_sets++;
    return ESP_OK;
}

// The frame-buffer lines pushed out of the cache since the last check.
static bool s_synced[PANEL_H];
static int s_syncs, s_sync_lo, s_sync_n; // pushes so far; the lines of the last one
static int64_t s_draw_us; // how long a push takes, so that the task has a "slowest" to log
esp_err_t esp_cache_msync(void *addr, size_t size, int flags)
{
    CHECK(flags == (ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED));
    const uint16_t *p = addr;
    CHECK(p >= s_fb && size % (PANEL_W * 2) == 0 && (p - s_fb) % PANEL_W == 0);
    const int lo = (int)((p - s_fb) / PANEL_W), n = (int)(size / (PANEL_W * 2));
    CHECK(n > 0 && lo + n <= PANEL_H);
    for (int i = lo; i < lo + n && i < PANEL_H; i++)
        s_synced[i] = true;
    s_syncs++;
    s_sync_lo = lo;
    s_sync_n = n;
    stub_now_us += s_draw_us;
    return ESP_OK;
}

// Every line that changed since the last check was pushed out. Returns how many changed.
static int check_synced(void)
{
    int changed = 0;
    for (int y = 0; y < PANEL_H; y++) {
        if (!memcmp(s_fb + y * PANEL_W, s_prev + y * PANEL_W, PANEL_W * 2)) continue;
        changed++;
        if (!s_synced[y]) {
            CHECK(!"a frame-buffer line changed but was not pushed out of the cache");
            break;
        }
    }
    memcpy(s_prev, s_fb, FB_PIXELS * 2);
    memset(s_synced, 0, sizeof(s_synced));
    return changed;
}

/* ---- Settings ------------------------------------------------------------------- */
static int s_flip_saved = -1, s_bright_saved = -1, s_font_saved = -1; // -1: none
static int *saved(const char *key)
{
    if (!strcmp(key, "flip")) return &s_flip_saved;
    if (!strcmp(key, "bright")) return &s_bright_saved;
    if (!strcmp(key, "font")) return &s_font_saved;
    CHECK(!"a setting screen.c doesn't have");
    return &s_flip_saved;
}
int setting_get_int(const char *key, int fallback)
{
    const int *v = saved(key);
    return *v == -1 ? fallback : *v;
}
static int s_bright_writes; // how often the brightness setting was written
static bool s_settings_full; // nothing more can be saved
bool setting_set_int(const char *key, int value)
{
    if (s_settings_full) return false;
    *saved(key) = value;
    s_bright_writes += !strcmp(key, "bright");
    return true;
}

/* ---- The keyboard ----------------------------------------------------------- */
static uint32_t s_key_ms; // when the last key was pressed, on the clock of esp_timer_get_time()
uint32_t keys_idle_ms(void)
{
    return (uint32_t)(stub_now_us / 1000) - s_key_ms;
}
static void press_key(void)
{
    s_key_ms = (uint32_t)(stub_now_us / 1000);
    stub_now_us += 1000; // the key is handled a little later
}

/* ---- The terminal --------------------------------------------------------------- */
static int s_rows, s_cols, s_resizes, s_snapshots, s_scrolled;
static uint32_t s_gen = 1;
static bool s_init_fails, s_attention;
static char s_text[64]; // what every row of the terminal shows
static term_cursor_t s_cursor;

bool term_init(int rows, int cols)
{
    s_rows = rows;
    s_cols = cols;
    return !s_init_fails;
}
void term_resize(int rows, int cols)
{
    CHECK(rows > 0 && rows <= TERM_MAX_ROWS && cols > 0 && cols <= TERM_MAX_COLS);
    s_rows = rows;
    s_cols = cols;
    s_resizes++;
    s_gen++;
}
void term_get_size(int *rows, int *cols)
{
    *rows = s_rows;
    *cols = s_cols;
}
uint32_t term_generation(void)
{
    return s_gen;
}
bool term_attention(uint32_t now_ms)
{
    return s_attention;
}
int term_scroll_offset(void)
{
    return s_scrolled;
}
void term_snapshot(cell_t *out, term_cursor_t *cur)
{
    s_snapshots++;
    const size_t n = strlen(s_text);
    for (int r = 0; r < s_rows; r++)
        for (int c = 0; c < s_cols; c++)
            out[r * s_cols + c] =
                (cell_t){.cp = n ? (unsigned char)s_text[(size_t)(r + c) % n] : ' ',
                         .fg = 0xffff,
                         .bg = 0x0000};
    *cur = s_cursor;
}
uint16_t rgb565(uint32_t c)
{
    return (c >> 8 & 0xf800) | (c >> 5 & 0x07e0) | (c >> 3 & 0x001f);
}
static void terminal_shows(const char *text)
{
    snprintf(s_text, sizeof(s_text), "%s", text);
    s_gen++;
}

/* ---- What the status bar asks ----------------------------------------------------- */
static shift_state_t s_shift;
static uint8_t s_mods;
static bool s_sym, s_trial;
static net_info_t s_net = {.state = NET_UP, .ssid = "home", .rssi = -55};
static vpn_state_t s_vpn = VPN_UP;
static vault_state_t s_vault = VAULT_OPEN;
static battery_t s_battery = {.valid = true, .percent = 80};
static int s_asked;               // board_battery() and net_info() calls
static time_t s_now = 1797000000; // 2026-12-12, in UTC

shift_state_t keymap_shift(void)
{
    return s_shift;
}
uint8_t keymap_mods(void)
{
    return s_mods;
}
bool keymap_sym(void)
{
    return s_sym;
}
net_info_t net_info(void)
{
    s_asked++;
    return s_net;
}
vpn_state_t vpn_state(void)
{
    return s_vpn;
}
static int s_vault_asked;
bool vault_looks_locked(void)
{
    s_vault_asked++;
    return s_vault == VAULT_LOCKED;
}
bool update_on_trial(void)
{
    return s_trial;
}
static voice_mark_t s_mic = VOICE_OFF;
voice_mark_t voice_mark(void)
{
    return s_mic;
}
battery_t board_battery(void)
{
    return s_battery;
}
// test/run.sh links screen.c with --wrap=time: its clock is this one.
time_t __wrap_time(time_t *t)
{
    if (t) *t = s_now;
    return s_now;
}

/* ---- Running the drawing task ------------------------------------------------------ */
static jmp_buf s_jump;
static int s_rounds_left;
static void on_delay(TickType_t ticks)
{
    CHECK(ticks <= 16); // the pace: a round every 16 ms, however long drawing took
    // No lock is held through the pause: font, flip and cover would wait.
    for (int i = 0; i < stub_nmutexes; i++)
        CHECK(!stub_mutexes[i]->held);
    CHECK(stub_critical_open == 0);
    check_synced();
    if (--s_rounds_left <= 0) longjmp(s_jump, 1);
}
static void rounds(int n)
{
    CHECK(stub_ntasks == 1 && !strcmp(stub_tasks[0].name, "screen"));
    s_rounds_left = n;
    stub_on_delay = on_delay;
    if (!setjmp(s_jump)) stub_tasks[0].fn(NULL);
    stub_on_delay = NULL;
}

static bool start(void)
{
    const bool ok = screen_start();
    if (ok) check_synced(); // screen_start() draws the first picture itself
    return ok;
}

static uint16_t *copy_fb(void)
{
    uint16_t *c = malloc(FB_PIXELS * 2);
    memcpy(c, s_fb, FB_PIXELS * 2);
    return c;
}
static bool fb_is(const uint16_t *picture)
{
    return !memcmp(s_fb, picture, FB_PIXELS * 2);
}
static char *status(void)
{
    static char t[400];
    screen_status_text(t, sizeof(t));
    return t;
}

#define LIT_ROUNDS (10000 / 16) // the lock screen stays lit 10 s after a key; a round is 16 ms

/* ---- Tests ----------------------------------------------------------------------- */
static void t_start(void)
{
    terminal_shows("hello");
    CHECK(start());
    // The panel: LCD and touch out of reset, the link at its usual rate (no
    // ST7121), the colour for "no data" set to black, then on.
    CHECK(s_features == (1 << BSP_FEATURE_LCD | 1 << BSP_FEATURE_TOUCH));
    CHECK(s_lane_mbps == BSP_LCD_MIPI_DSI_LANE_BITRATE_MBPS);
    CHECK(MIPI_DSI_BRIDGE.dpi_rsv_dpi_data.val == 0 &&
          MIPI_DSI_BRIDGE.dpi_config_update.dpi_config_update == 1);
    CHECK(s_panel_on == 1);
    // Nothing saved: medium font, not turned, 70 %.
    CHECK(s_rows == 29 && s_cols == 106 && !strcmp(screen_font_name(), "medium"));
    CHECK(s_brightness == 70);
    bool flip = true;
    int cell_h = 0;
    CHECK(screen_view(&flip, &cell_h) && !flip && cell_h == 24);
    // The drawing task: core 1, above the shell's priority, below the keyboard's.
    CHECK(stub_tasks[0].stack == 6144 && stub_tasks[0].priority == 6 && stub_tasks[0].core == 1);
    CHECK(strstr(s_log, "106 x 29 characters, other panel"));
    // The first picture is all there, and all of it pushed out.
    CHECK(s_syncs == 1);
    int lit = 0;
    for (int i = 0; i < FB_PIXELS; i++)
        lit += s_fb[i] == 0xffff;
    CHECK(lit > 1000); // the terminal's white text
    rounds(3);
    CHECK(stub_now_us == 200000 + 3 * 16000); // the 200 ms for the panel, then 16 ms a round
}

static void t_start_st7121(void)
{
    s_st7121 = true;
    CHECK(start());
    CHECK(s_lane_mbps == 965);
    CHECK(strstr(s_log, "ST7121 panel"));
}

// Any part missing: false, and no drawing task that would draw into nothing.
static void t_start_fails(void)
{
    // screen_start() runs five times in this one process, and each run takes
    // its cell grids afresh: on the Tab5 a failed start is not tried again.
    __lsan_disable();
    s_display_fails = true;
    CHECK(!start());
    s_display_fails = false;
    s_fb_fails = true;
    CHECK(!start());
    s_fb_fails = false;
    stub_heap_fails = true;
    CHECK(!start());
    s_init_fails = true;
    CHECK(!start());
    s_init_fails = false;
    CHECK(stub_ntasks == 0);
    stub_task_create_fails = true;
    CHECK(!start());
}

// Brightness: 5..100 %, also for a value saved by an older firmware or by hand.
static void t_brightness(void)
{
    s_bright_saved = 250;
    CHECK(start());
    CHECK(s_brightness == 100);
    CHECK(screen_brightness(10) == 100 && s_brightness == 100 && s_bright_saved == 100);
    CHECK(screen_brightness(-30) == 70 && s_brightness == 70 && s_bright_saved == 70);
    CHECK(screen_brightness(-1000) == 5 && s_brightness == 5 && s_bright_saved == 5);
    CHECK(screen_brightness(-5) == 5);
    // The backlight is set only when it changes: at the start, 70 and 5.
    CHECK(screen_brightness(0) == 5 && s_brightness_sets == 3);
}
static void t_brightness_saved_low(void)
{
    s_bright_saved = 0; // the backlight off: nothing on the glass, and no way to see why
    CHECK(start());
    CHECK(s_brightness == 5);
}
static void t_brightness_saved_negative(void)
{
    s_bright_saved = -2147483647 - 1;
    CHECK(start());
    CHECK(s_brightness == 5);
    CHECK(screen_brightness(2147483647 - 5) == 100); // no overflow on the way
}

// The lock screen dims the backlight to a tenth of the user's brightness, and
// the user's brightness comes back as it goes. The saved setting is never
// touched by that.
static void t_lock_dims(void)
{
    s_bright_saved = 70;
    CHECK(start());
    CHECK(s_brightness == 70);
    const int writes = s_bright_writes;
    rounds(3); // nobody typed for a while: the Tab5 locked itself
    screen_cover("Locked");
    CHECK(s_brightness == 7); // at once, not a round later
    rounds(5);
    screen_cover("Locked\n\nPassphrase: ________"); // a new text is no key press
    rounds(1);
    CHECK(s_brightness == 7);
    // A key on the lock screen: the user's brightness, for typing the passphrase.
    press_key();
    rounds(1);
    CHECK(s_brightness == 70);
    screen_cover("Locked\n\nPassphrase: *_______");
    rounds(LIT_ROUNDS - 10);
    CHECK(s_brightness == 70);
    rounds(20); // ten seconds without a key: dim again
    CHECK(s_brightness == 7);
    press_key();
    rounds(1);
    CHECK(s_brightness == 70);
    rounds(LIT_ROUNDS + 10);
    CHECK(s_brightness == 7);
    // Unlocked: the user's brightness at once, and it stays.
    screen_cover(NULL);
    CHECK(s_brightness == 70);
    rounds(LIT_ROUNDS + 10);
    CHECK(s_brightness == 70);
    CHECK(s_bright_writes == writes && s_bright_saved == 70);
}

// `lock` is typed: its Enter came just before the lock screen. That key was
// for the console, not for the lock screen, so it dims at once.
static void t_lock_dims_after_lock_command(void)
{
    CHECK(start());
    rounds(2);
    press_key();
    screen_cover("Locked");
    CHECK(s_brightness == 7);
    rounds(2);
    CHECK(s_brightness == 7);
}

// Never darker than 5 %, the lowest the keys allow: "Locked" stays readable.
static void t_lock_dim_minimum(void)
{
    s_bright_saved = 30;
    CHECK(start());
    screen_cover("Locked");
    CHECK(s_brightness == 5);
    screen_cover(NULL);
    CHECK(s_brightness == 30);
    screen_brightness(70);
    screen_cover("Locked");
    CHECK(s_brightness == 10);
    screen_cover(NULL);
    // At 5 % there is nothing to dim: the backlight is not even set.
    screen_brightness(-100);
    const int sets = s_brightness_sets;
    screen_cover("Locked");
    rounds(2);
    screen_cover(NULL);
    CHECK(s_brightness == 5 && s_brightness_sets == sets);
}

// The brightness keys work on the lock screen, as before. Such a key is a key
// press too (keyboard.c counts it before it acts on it), so the screen is lit
// and shows the new brightness, which is saved; it then dims to a tenth of it.
static void t_lock_brightness_keys(void)
{
    s_bright_saved = 70;
    CHECK(start());
    screen_cover("Locked");
    CHECK(s_brightness == 7);
    rounds(2);
    press_key();
    CHECK(screen_brightness(10) == 80);
    CHECK(s_brightness == 80 && s_bright_saved == 80);
    rounds(LIT_ROUNDS + 10);
    CHECK(s_brightness == 8);
    press_key();
    CHECK(screen_brightness(-1000) == 5 && s_brightness == 5 && s_bright_saved == 5);
    rounds(LIT_ROUNDS + 10);
    CHECK(s_brightness == 5);
    press_key();
    CHECK(screen_brightness(30) == 35 && s_brightness == 35);
    screen_cover(NULL);
    CHECK(s_brightness == 35 && s_bright_saved == 35);
}

// Fonts: the saved one if it is one of the three, else medium.
static void t_fonts(void)
{
    s_font_saved = 0;
    CHECK(start());
    CHECK(s_rows == 35 && s_cols == 128 && !strcmp(screen_font_name(), "small"));
    bool saved = false;
    CHECK(!screen_font_step(-1, NULL) && s_resizes == 0 && s_font_saved == 0);
    CHECK(screen_font_step(1, &saved) && saved && s_rows == 29 && s_cols == 106 &&
          s_font_saved == 1);
    CHECK(screen_font_step(1, NULL) && s_rows == 21 && s_cols == 80 && s_font_saved == 2);
    CHECK(!strcmp(screen_font_name(), "large"));
    CHECK(!screen_font_step(1, NULL) && s_font_saved == 2);
    // Not saved: it changes all the same, and `font` can say so
    s_settings_full = true;
    CHECK(screen_font_step(-1, &saved) && !saved && s_rows == 29 && s_font_saved == 2);
    CHECK(!screen_flip());
    s_settings_full = false;
    CHECK(screen_flip() && screen_font_step(1, &saved) && saved && s_font_saved == 2);
    bool flip;
    int cell_h;
    screen_view(&flip, &cell_h);
    CHECK(cell_h == 32);
    rounds(2); // the whole screen drawn again in the new size
    CHECK(s_rows == 21 && s_cols == 80);
    for (int i = 0; i < stub_nmutexes; i++)
        CHECK(!stub_mutexes[i]->held);
}
static void t_font_saved_wrong(void)
{
    s_font_saved = 3;
    CHECK(start());
    CHECK(!strcmp(screen_font_name(), "medium"));
}
static void t_font_saved_negative(void)
{
    s_font_saved = -7;
    CHECK(start());
    CHECK(!strcmp(screen_font_name(), "medium"));
}

// The terminal was resized by someone else (a session that asked for another
// size): the drawing task puts it back to what fits the screen.
static void t_size_put_back(void)
{
    CHECK(start());
    s_rows = 10;
    s_cols = 40;
    rounds(1);
    CHECK(s_rows == 29 && s_cols == 106);
}

// Only what changed is drawn and pushed out; with nothing changed, nothing is.
static void t_only_changes(void)
{
    terminal_shows("abc");
    CHECK(start());
    rounds(2);
    const int syncs = s_syncs;
    rounds(1); // a restarted task looks at the terminal again: nothing differs, nothing is drawn
    rounds(5);
    CHECK(s_syncs == syncs);
    // The cursor in the top left cell: 12 landscape columns from x = 4 (the
    // 106 columns are centred), which are the 12 frame-buffer lines at the
    // panel's other end: only those are drawn and pushed.
    s_cursor = (term_cursor_t){.row = 0, .col = 0, .visible = true, .shape = 1};
    s_gen++;
    rounds(1);
    CHECK(s_syncs == syncs + 1 && s_sync_lo == PANEL_H - 4 - 12 && s_sync_n == 12);
    // Turned, the same cell is at the start of the frame buffer.
    screen_flip();
    rounds(1);
    s_cursor.col = 1;
    s_gen++;
    rounds(1);
    CHECK(s_sync_lo == 4 && s_sync_n == 24); // the cell it left and the one it went to
    // A cursor past the last column (as libvterm has it after the last
    // character of a line) is not drawn at all, and nothing is drawn beyond.
    s_cursor.col = s_cols;
    s_cursor.row = s_rows - 1;
    s_gen++;
    rounds(1);
}

// The lock screen: whatever the terminal holds, the glass shows the same.
static void t_lock_screen(void)
{
    terminal_shows("secret-session-text");
    s_cursor = (term_cursor_t){.row = 3, .col = 5, .visible = true, .shape = 2};
    CHECK(start());
    const uint16_t *open = copy_fb();
    screen_cover("Locked\n\nPassphrase: ****____");
    bool flip;
    int cell_h;
    CHECK(!screen_view(&flip, &cell_h)); // touch does nothing while it is up
    const int snapshots = s_snapshots;
    rounds(2);
    CHECK(!fb_is(open));
    uint16_t *locked = copy_fb();
    // Another session, another cursor: not one pixel differs, and the
    // terminal's cells were never even read.
    terminal_shows("other text with more !@#$ in it");
    s_cursor = (term_cursor_t){.row = 10, .col = 50, .visible = true, .shape = 1};
    rounds(3);
    CHECK(fb_is(locked));
    s_text[0] = '\0';
    s_gen++;
    rounds(2);
    CHECK(fb_is(locked));
    CHECK(s_snapshots == snapshots);
    // The scrolled-back state is the terminal's too: it doesn't show either.
    s_scrolled = 12;
    rounds(1);
    s_scrolled = 0;
    rounds(1);
    CHECK(fb_is(locked));
    // The "needs you" mark: on, then off again, and the rest stays as it was.
    s_attention = true;
    rounds(1);
    CHECK(!fb_is(locked));
    s_attention = false;
    rounds(1);
    CHECK(fb_is(locked));
    // A new text for the lock screen (a star more) is drawn without the terminal.
    screen_cover("Locked\n\nPassphrase: *****___");
    rounds(1);
    CHECK(!fb_is(locked) && s_snapshots == snapshots);
    // Unlocked: the terminal comes back, drawn from scratch.
    screen_cover(NULL);
    CHECK(screen_view(&flip, &cell_h));
    rounds(1);
    CHECK(s_snapshots > snapshots);
    free(locked);
    free((void *)open);
}

// The lock screen's text is centred; text wider than the screen is cut at its
// edges, never drawn outside them.
static void t_lock_screen_wide(void)
{
    s_font_saved = 2; // large: 80 columns
    CHECK(start());
    char text[200];
    memset(text, 'W', 150);
    text[150] = '\0';
    screen_cover(text);
    s_attention = true;
    rounds(2);
    screen_cover("short\n\n\nlines\n");
    rounds(2);
    // Longer than the 255 characters it keeps: cut, not overflowing.
    char longer[600];
    memset(longer, 'x', sizeof(longer) - 1);
    longer[sizeof(longer) - 1] = '\0';
    screen_cover(longer);
    rounds(1);
}

// More lines than the screen has rows: the first ones are shown, from the top.
// The text used to start above the first row, which wrote in front of the
// cell grid.
static void t_lock_screen_tall(void)
{
    s_font_saved = 2; // large: 21 rows
    CHECK(start());
    char text[256] = "";
    for (int i = 0; i < 40; i++)
        snprintf(text + strlen(text), sizeof(text) - strlen(text), "line %02d\n", i);
    screen_cover(text);
    rounds(1);
    uint16_t *tall = copy_fb();
    text[21 * 8 - 1] = '\0'; // the 21 that fit
    screen_cover(text);
    rounds(1);
    CHECK(fb_is(tall));
    free(tall);
}

// Turned by 180 degrees: the same picture, each pixel where its opposite was.
// The pushed-out lines are checked after every round as always, so a flip that
// pushed the wrong lines would show here.
static void t_flip(void)
{
    terminal_shows("flip me: Ag|y_");
    s_cursor = (term_cursor_t){.row = 2, .col = 7, .visible = true, .shape = 1};
    CHECK(start());
    uint16_t *upright = copy_fb();
    screen_flip();
    CHECK(s_flip_saved == 1);
    bool flip = false;
    int cell_h;
    CHECK(screen_view(&flip, &cell_h) && flip);
    rounds(1);
    int wrong = 0;
    for (int i = 0; i < FB_PIXELS; i++)
        wrong += s_fb[i] != upright[FB_PIXELS - 1 - i];
    CHECK(wrong == 0);
    // Small changes land on the turned picture too: a cursor that moves.
    s_cursor.col = 8;
    s_gen++;
    rounds(1);
    screen_flip();
    CHECK(s_flip_saved == 0);
    rounds(1);
    s_cursor.col = 7;
    s_gen++;
    rounds(1);
    CHECK(fb_is(upright));
    free(upright);
}
static void t_flip_saved(void)
{
    s_flip_saved = 1;
    CHECK(start());
    bool flip = false;
    int cell_h;
    CHECK(screen_view(&flip, &cell_h) && flip);
    s_cursor = (term_cursor_t){.row = 0, .col = 0, .visible = true, .shape = 3};
    s_gen++;
    rounds(1); // pushes the right lines: the ones at the other end of the panel
}

// The status bar's text, for the screen dump over USB.
static void t_status_text(void)
{
    char t[400];
    memset(t, '#', sizeof(t));
    screen_status_text(t, sizeof(t));
    CHECK(t[0] == '\0'); // nothing drawn yet: an empty string, not garbage
    CHECK(start());
    const int entries = stub_critical_entries;
    // In the order statusbar.c lays the pieces out: from the right edge, then the label.
    CHECK(!strcmp(status(), "[UTC] [14:40] [80%] [home] [█] [VPN] [tab5]"));
    CHECK(stub_critical_entries == entries + 1 && stub_critical_open == 0);
    CHECK(strstr(status(), "[tab5]") && strstr(status(), "home") && strstr(status(), "80%"));
    status_left("ssh me@pc.local");
    rounds(1);
    CHECK(strstr(status(), "[ssh me@pc.local]") && !strstr(status(), "tab5"));
    status_left("");
    rounds(1);
    CHECK(strstr(status(), "[tab5]"));
    // A buffer smaller than the text: cut, and always ended.
    char small[8];
    memset(small, '#', sizeof(small));
    screen_status_text(small, sizeof(small));
    CHECK(small[7] == '\0' && !strcmp(small, "[UTC] ["));
    char one[1] = {'#'};
    screen_status_text(one, 1);
    CHECK(one[0] == '\0');
    screen_status_text(one, 0); // no room at all: not even the NUL
    CHECK(one[0] == '\0');
    // The clock before the network time: dashes, and no zone.
    s_now = 1000000;
    rounds(1);
    CHECK(strstr(status(), "--:--") && !strstr(status(), "UTC"));
    // The keyboard and the scrolled-back view.
    s_shift = SHIFT_LOCK;
    s_mods = MOD_CTRL | MOD_ALT;
    s_sym = true;
    rounds(1);
    CHECK(strstr(status(), "CAPS") && strstr(status(), "Ctrl") && strstr(status(), "Alt") &&
          strstr(status(), "Sym"));
    s_shift = SHIFT_ONCE;
    rounds(1);
    CHECK(strstr(status(), "Shift"));
    s_scrolled = 42;
    rounds(1);
    CHECK(strstr(status(), "42 lines back"));
}

// What the status bar says about the rest: locked, a trial, Wi-Fi joining, a
// VPN that failed, no battery, "needs you". Asking the other chips happens at
// most once a second, not 60 times.
static void t_status_states(void)
{
    s_vault = VAULT_LOCKED;
    s_trial = true;
    s_net.state = NET_JOINING;
    s_vpn = VPN_FAILED;
    s_battery.valid = false;
    s_attention = true;
    CHECK(start());
    const char *t = status();
    CHECK(strstr(t, "Wi-Fi...") && !strstr(t, "home") && !strstr(t, "80%"));
    CHECK(strstr(t, STATUS_WANTED));
    s_net.state = NET_FAILED;
    s_vpn = VPN_NONE;
    s_asked = 0;
    s_vault_asked = 0;
    rounds(130); // a little over 2 seconds
    CHECK(s_asked == 2 && s_vault_asked == 2);
    CHECK(strstr(status(), "no Wi-Fi"));
    s_vpn = VPN_WAITING;
    s_battery = (battery_t){.valid = true, .charging = true, .percent = 5};
    rounds(70);
    CHECK(strstr(status(), "5%"));
}

// The low-battery notice: at 10 % without a charger, for a minute, once.
// The battery is read once a second, so a reading shows within 63 rounds.
#define SECOND 63
static void t_battery_low(void)
{
    s_battery = (battery_t){.valid = true, .percent = 11};
    CHECK(start());
    rounds(SECOND);
    CHECK(strstr(status(), "[11%]") && !strstr(status(), "battery low"));
    s_battery.percent = 10;
    rounds(SECOND);
    CHECK(strstr(status(), "[10%] [battery low]"));
    rounds(55 * SECOND);
    CHECK(strstr(status(), "[battery low]"));
    rounds(6 * SECOND); // a minute is over
    CHECK(!strstr(status(), "battery low") && strstr(status(), "[10%]"));
    // Lower, and a reading that wanders back over 10 %: not again.
    s_battery.percent = 9;
    rounds(SECOND);
    s_battery.percent = 11;
    rounds(SECOND);
    s_battery.percent = 8;
    rounds(2 * SECOND);
    CHECK(!strstr(status(), "battery low"));
    // A charger, without a charge above 10 %: not again either.
    s_battery.charging = true;
    rounds(SECOND);
    s_battery.charging = false;
    rounds(2 * SECOND);
    CHECK(!strstr(status(), "battery low") && strstr(status(), "[8%]"));
    // Charged above 10 %, then down again: once more.
    s_battery = (battery_t){.valid = true, .charging = true, .percent = 40};
    rounds(SECOND);
    CHECK(strstr(status(), "[+40%]"));
    s_battery = (battery_t){.valid = true, .percent = 10};
    rounds(SECOND);
    CHECK(strstr(status(), "[battery low]"));
    // The charger goes in: the notice goes at the next reading.
    s_battery.charging = true;
    rounds(SECOND);
    CHECK(strstr(status(), "[+10%]") && !strstr(status(), "battery low"));
}

// Charging at 5 %, or no battery reading: no notice.
static void t_battery_low_charging(void)
{
    s_battery = (battery_t){.valid = true, .charging = true, .percent = 5};
    CHECK(start());
    rounds(3 * SECOND);
    CHECK(strstr(status(), "[+5%]") && !strstr(status(), "battery low"));
    s_battery = (battery_t){.valid = false};
    rounds(3 * SECOND);
    CHECK(!strstr(status(), "battery low") && !strstr(status(), "%]"));
}

// A Wi-Fi name is from outside: whatever its bytes (net.c already keeps
// control codes out), the bar is drawn through the UTF-8 decoder, and the
// text copy stays one whole string with the label at its end.
static void t_status_odd_wifi_name(void)
{
    snprintf(s_net.ssid, sizeof(s_net.ssid),
             "caf\xc3\xa9 \xff\xc3 \xf0\x9f\x93\xb6 32-bytes-long-name");
    CHECK(start());
    rounds(1);
    const char *t = status();
    CHECK(strstr(t, "caf\xc3\xa9") && !strcmp(t + strlen(t) - 6, "[tab5]"));
}

// The slowest redraw is logged as it grows, for a look at the board's log.
static void t_slowest_logged(void)
{
    CHECK(start());
    s_draw_us = 5000;
    terminal_shows("x");
    rounds(1);
    CHECK(strstr(s_log, "Slowest redraw so far: 5000 us"));
}

/* ---- Running the tests -------------------------------------------------------- */
static int run(const char *name, void (*test)(void))
{
    fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
        s_test = name;
        stub_on_log = on_log;
        setenv("TZ", "UTC0", 1);
        s_fb = calloc(FB_PIXELS, 2);
        s_prev = calloc(FB_PIXELS, 2);
        test();
        CHECK(stub_critical_open == 0);
        exit(s_failed != 0);
    }
    int status;
    waitpid(pid, &status, 0);
    const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    printf("%s screen %s\n", ok ? "ok  " : "FAIL", name);
    return !ok;
}
#define RUN(t) failed += run(#t + 2, t)

int main(void)
{
    int failed = 0;
    RUN(t_start);
    RUN(t_start_st7121);
    RUN(t_start_fails);
    RUN(t_brightness);
    RUN(t_brightness_saved_low);
    RUN(t_brightness_saved_negative);
    RUN(t_lock_dims);
    RUN(t_lock_dims_after_lock_command);
    RUN(t_lock_dim_minimum);
    RUN(t_lock_brightness_keys);
    RUN(t_fonts);
    RUN(t_font_saved_wrong);
    RUN(t_font_saved_negative);
    RUN(t_size_put_back);
    RUN(t_only_changes);
    RUN(t_lock_screen);
    RUN(t_lock_screen_wide);
    RUN(t_lock_screen_tall);
    RUN(t_flip);
    RUN(t_flip_saved);
    RUN(t_status_text);
    RUN(t_status_states);
    RUN(t_status_odd_wifi_name);
    RUN(t_battery_low);
    RUN(t_battery_low_charging);
    RUN(t_slowest_logged);
    printf(failed ? "%d test(s) of screen.c failed\n" : "screen.c: all tests passed\n", failed);
    return failed != 0;
}
