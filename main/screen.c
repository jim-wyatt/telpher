/*
 * The screen, without LVGL (a graphics library for buttons and windows, which
 * a grid of characters doesn't need).
 *
 * The BSP (M5Stack's "board support package", a component that knows how this
 * board is wired) starts the panel; after that we own its frame buffer (720 x
 * 1280 RGB565 in PSRAM, which the display hardware reads out continuously).
 * PSRAM is the 32 MB memory chip next to the processor: slower than the less
 * than 1 MB of RAM inside the chip, but big enough for pictures. A
 * task looks 60 times a second whether the terminal changed, compares every
 * character cell with what is already on the glass, and redraws only the
 * cells that differ. Typing a letter touches two cells, not a megapixel.
 *
 * The CPU's writes land in its cache (a small fast copy of recent memory)
 * and reach PSRAM only later, so after drawing the touched part is pushed out
 * to PSRAM with esp_cache_msync(); otherwise the display would keep showing
 * old pixels. The display hardware reads PSRAM by itself (DMA: a copy engine
 * that works without the CPU), so it never sees what is still in the cache.
 *
 * Works with: term.c (what to draw, and the "needs you" mark), render.c (how
 * a cell is drawn), statusbar.c (the bottom row), touch.c (asks for the flip
 * and the font size), keymap.c, net.c, board.c, vpn.c, vault.c and
 * update.c (what the status bar shows). docs/how-it-works.md: "Screen".
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "app.h"
#include "bsp/m5stack_tab5.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/mipi_dsi_brg_ll.h"
#include "keymap.h"
#include "render.h"
#include "statusbar.h"
#include "update.h"
#include "vault.h"
#include "vpn.h"

static const char *TAG = "screen";

// The font files are built into the app (EMBED_FILES in main/CMakeLists.txt);
// the build names their start after the file. asm("...") gives the C name we
// use for that symbol.
extern const uint8_t font_s[] asm("_binary_term10x20_bin_start");
extern const uint8_t font_m[] asm("_binary_term12x24_bin_start");
extern const uint8_t font_l[] asm("_binary_term16x32_bin_start");
static const uint8_t *const FONTS[] = {font_s, font_m, font_l};
static const char *const FONT_NAMES[] = {"small", "medium", "large"};
#define N_FONTS 3

static uint16_t *s_fb;
static font_t s_font;
static int s_font_index, s_rows, s_cols, s_brightness;
static bool s_flip;
static volatile bool s_redraw_all;    // volatile: set by other tasks, read by the drawing task
static cell_t *s_next, *s_shown;      // wanted / on the glass, rows + 1 for the status bar
// A FreeRTOS mutex: only one task at a time may hold it. Here it keeps font and
// flip changes away from the drawing task while it draws.
static SemaphoreHandle_t s_lock;      // font and flip changes vs. the drawing task
static char s_left[112];
static int s_dirty_lo, s_dirty_hi;    // frame-buffer lines touched in this round
static char s_cover[256];             // the lock screen's text: while set, the terminal is not drawn
static bool s_cover_changed;
// The status bar's pieces as text (screen_status_text()); written by the drawing
// task, read by the keyboard task, so copied in and out under a short lock.
static char s_status_text[320];
static portMUX_TYPE s_status_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_wanted, s_cover_wanted; // the "needs you" mark (term_attention()): now, and on the lock screen
static int s_backlight = -1;          // what the backlight was last set to, in percent
static uint32_t s_cover_since_ms;     // when the lock screen came up

#define CURSOR_SHIFT 4                // the cursor shape is kept in the cell's attr

// Note that landscape columns x .. x + w - 1 were drawn. They are rows of the
// portrait panel, so that is what s_dirty_lo/hi count: frame-buffer lines.
static void mark(int x, int w)
{
    const int a = s_flip ? x : PANEL_H - x - w, b = a + w;
    if (a < s_dirty_lo) s_dirty_lo = a;
    if (b > s_dirty_hi) s_dirty_hi = b;
}

// Called with s_lock held, or before the drawing task runs.
static void use_font(int index)
{
    s_font_index = index;
    font_open(&s_font, FONTS[index]);
    s_cols = SCREEN_W / s_font.w;
    s_rows = SCREEN_H / s_font.h - 1; // the last row is the status bar
    s_redraw_all = true;
}

/* ---- Backlight ------------------------------------------------------------ */
// The lock screen dims the backlight: nobody is reading it, and a Tab5 left
// locked on a desk runs longer. A tenth of the user's brightness, but not
// below the lowest the keys allow, so "Locked" can still be read. A key
// pressed on the lock screen lights it at the user's brightness for LIT_MS,
// which is enough to type the passphrase. The user's brightness itself is
// never changed by this: only what the backlight is set to.
#define DIM_MIN 5 // percent, as low as screen_brightness() goes
#define LIT_MS  10000

// Milliseconds since the start: the same clock as keys_idle_ms().
static uint32_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

// Set the backlight to what it should be now, if that changed. Called with
// s_lock held, or before the drawing task runs.
static void set_backlight(void)
{
    int want = s_brightness;
    if (s_cover[0]) {
        const uint32_t idle = keys_idle_ms();
        // Only keys pressed while the lock screen was up count: the Enter of
        // `lock` must not keep it lit.
        const bool typed = idle < now_ms() - s_cover_since_ms && idle < LIT_MS;
        if (!typed) want = s_brightness / 10 > DIM_MIN ? s_brightness / 10 : DIM_MIN;
    }
    if (want == s_backlight) return;
    s_backlight = want;
    bsp_display_brightness_set(want);
}

/* ---- Status bar ----------------------------------------------------------- */
#define BAR_BG  0x1c2833              // the status bar's background
#define CALL_FG 0x0b0f14              // the "needs you" mark: dark on orange
#define CALL_BG 0xff7043
#define ALARM_FG 0xffffff // the low-battery notice: white on red
#define ALARM_BG 0xc62828

// The low-battery notice stays a minute: long enough to be seen by somebody
// using the Tab5, and it covers nothing. The red percent stays after it.
#define BATTERY_NOTICE_US (60 * 1000000LL)
static bool s_battery_warned; // see status_battery_warn()
static int64_t s_battery_notice_until;

// The colours of a piece of the bar: the colour for its role, on the bar's
// background, but for the two that have a background of their own.
static void piece_colors(status_color_t role, uint32_t *fg, uint32_t *bg)
{
    static const uint32_t COLORS[] = {
        [SC_LABEL] = 0xff7043, [SC_MODS] = 0xf2c45a, [SC_CLOCK] = 0xffffff, [SC_TEXT] = 0xc9d1d9,
        [SC_DIM] = 0x9aa5b1,   [SC_WIFI] = 0x5ea8ff, [SC_OK] = 0x6fd88b,    [SC_WARN] = 0xf2c45a,
        [SC_BAD] = 0xff6b6b,   [SC_CALL] = CALL_FG,  [SC_ALARM] = ALARM_FG,
    };
    *fg = COLORS[role];
    *bg = BAR_BG;
    if (role == SC_CALL) *bg = CALL_BG;
    if (role == SC_ALARM) *bg = ALARM_BG;
}

// board_battery(), and the start of the low-battery notice when it is due. A
// charger ends the notice: the user has done what it asks.
static battery_t read_battery(void)
{
    const battery_t b = board_battery();
    if (b.valid && status_battery_warn(&s_battery_warned, b.percent, b.charging)) {
        s_battery_notice_until = esp_timer_get_time() + BATTERY_NOTICE_US;
    }
    if (b.charging) s_battery_notice_until = 0;
    return b;
}

// status_layout() for this screen, with the low-battery notice while it is up:
// screen.c keeps its time, statusbar.c only lays it out.
static int layout(status_in_t in, status_piece_t *out)
{
    in.battery_low = esp_timer_get_time() < s_battery_notice_until;
    return status_layout(&in, s_cols, out);
}

static void put_text(cell_t *row, int col, const char *s, uint32_t fg, uint32_t bg)
{
    while (*s && col < s_cols) {
        const uint32_t cp = render_utf8(&s);
        row[col++] = (cell_t){.cp = cp, .fg = rgb565(fg), .bg = rgb565(bg)};
    }
}

// Fill the status bar's cells: collect what the other modules know, and let
// statusbar.c decide what fits.
static void build_status(cell_t *row)
{
    static battery_t bat;
    static net_info_t net;
    static bool locked;
    static int64_t next_us;
    // These ask other chips or the flash: once a second is plenty.
    if (esp_timer_get_time() >= next_us) {
        next_us = esp_timer_get_time() + 1000000;
        bat = read_battery();
        net = net_info();
        locked = vault_looks_locked(); // never waits, also while a passphrase is being set
    }
    for (int c = 0; c < s_cols; c++) row[c] = (cell_t){.cp = ' ', .fg = 0, .bg = rgb565(BAR_BG)};

    // Middle: what the keyboard is doing
    char mods[48], mods_short[24];
    const shift_state_t sh = keymap_shift();
    const uint8_t m = keymap_mods();
    const int back = term_scroll_offset();
    snprintf(mods, sizeof(mods), "%s%s%s%s", sh == SHIFT_LOCK ? " CAPS" : sh != SHIFT_OFF ? " Shift" : "",
             m & MOD_CTRL ? " Ctrl" : "", m & MOD_ALT ? " Alt" : "", keymap_sym() ? " Sym" : "");
    // The same as the symbols on keyboards, for a narrow screen
    snprintf(mods_short, sizeof(mods_short), "%s%s%s%s", sh == SHIFT_LOCK ? " ⇪" : sh != SHIFT_OFF ? " ⇧" : "",
             m & MOD_CTRL ? " ⌃" : "", m & MOD_ALT ? " ⌥" : "", keymap_sym() ? " Sym" : "");
    if (back) {
        snprintf(mods, sizeof(mods), " ↑ %d lines back", back);
        snprintf(mods_short, sizeof(mods_short), " ↑%d", back);
    }

    // Time: before the first network time the clock says 1970 or so
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char clock[8] = "--:--", zone[8] = "";
    if (now >= 1767225600) { // 2026-01-01: later than this firmware
        snprintf(clock, sizeof(clock), "%02d:%02d", tm.tm_hour, tm.tm_min);
        strftime(zone, sizeof(zone), "%Z", &tm); // "UTC" when no time zone was set with `tz`
    }
    const bool up = net.state == NET_UP;
    const vpn_state_t v = vpn_state();
    const status_in_t in = {
        .left = s_left[0] ? s_left : "tab5",
        .mods = mods,
        .mods_short = mods_short,
        .clock = clock,
        .zone = zone,
        .wifi = up                                                      ? net.ssid
                : net.state == NET_STARTING || net.state == NET_JOINING ? "Wi-Fi..."
                                                                        : "no Wi-Fi",
        .wifi_up = up,
        .bars = up ? status_bars(net.rssi) : 0,
        .battery = bat.valid ? bat.percent : -1,
        .charging = bat.charging,
        .vpn = v == VPN_NONE     ? 0
               : v == VPN_UP     ? 2
               : v == VPN_FAILED ? 3
                                 : 1,
        .locked = locked,
        .trial = update_on_trial(),
        .wanted = s_wanted,
        .mic = (int)voice_mark(),
    };
    static status_piece_t pieces[STATUS_MAX_PIECES];
    const int n = layout(in, pieces);
    char text[sizeof(s_status_text)] = "";
    size_t used = 0;
    for (int i = 0; i < n; i++) {
        uint32_t fg, bg;
        piece_colors(pieces[i].color, &fg, &bg);
        put_text(row, pieces[i].col, pieces[i].text, fg, bg);
        const int w = snprintf(text + used, sizeof(text) - used, "%s[%s]", used ? " " : "", pieces[i].text);
        if (w > 0) used = used + (size_t)w < sizeof(text) ? used + (size_t)w : sizeof(text) - 1;
    }
    taskENTER_CRITICAL(&s_status_lock);
    memcpy(s_status_text, text, sizeof(text));
    taskEXIT_CRITICAL(&s_status_lock);
}

// The status bar as text, for the screen dump over USB (keyboard.c, Ctrl+T), so
// that a test can see it without a camera: every piece in [ ], in the order
// statusbar.c lays them out (from the right edge leftwards, then the label).
void screen_status_text(char *out, size_t n)
{
    if (!n) return;
    const size_t k = n < sizeof(s_status_text) ? n : sizeof(s_status_text);
    taskENTER_CRITICAL(&s_status_lock); // only a copy in here: nothing that could wait
    memcpy(out, s_status_text, k);
    taskEXIT_CRITICAL(&s_status_lock);
    out[k - 1] = 0;
}

/* ---- Drawing task ----------------------------------------------------------- */
static bool same(const cell_t *a, const cell_t *b)
{
    return a->cp == b->cp && a->fg == b->fg && a->bg == b->bg && a->attr == b->attr;
}

// One round of drawing: get the wanted cells into s_next (the terminal, or
// the lock screen's text), compare them with s_shown, draw the differences,
// and push the lines that changed out of the cache. The status bar is looked
// at every round, the terminal only when terminal_changed.
static void draw(bool terminal_changed)
{
    int rows, cols;
    term_get_size(&rows, &cols);
    if (rows != s_rows || cols != s_cols) term_resize(s_rows, s_cols);
    s_dirty_lo = PANEL_H;
    s_dirty_hi = 0;
    if (s_redraw_all) { // also clears the few pixels cells don't cover
        render_fill(s_fb, s_flip, 0, 0, SCREEN_W, SCREEN_H, rgb565(0x0b0f14));
        mark(0, SCREEN_W);
        memset(s_shown, 0, sizeof(cell_t) * (TERM_MAX_ROWS + 1) * TERM_MAX_COLS);
        terminal_changed = true;
        s_redraw_all = false;
    }
    const int x0 = (SCREEN_W - s_cols * s_font.w) / 2;
    s_wanted = term_attention(esp_timer_get_time() / 1000);
    if (s_cover[0]) { // locked: the terminal's text never gets as far as the cells
        if (terminal_changed || s_cover_changed || s_cover_wanted != s_wanted) {
            s_cover_changed = false;
            s_cover_wanted = s_wanted;
            terminal_changed = true;
            const cell_t blank = {.cp = ' ', .fg = rgb565(0xc9d1d9), .bg = rgb565(0x0b0f14)};
            for (int i = 0; i < s_rows * s_cols; i++) s_next[i] = blank;
            int lines = 1;
            for (const char *p = s_cover; *p; p++) lines += *p == '\n';
            // More lines than rows: the first ones, from the top row, not from above it.
            int row = lines < s_rows ? (s_rows - lines) / 2 : 0;
            for (const char *p = s_cover; *p && row < s_rows; row++) {
                const char *end = strchr(p, '\n');
                const int len = end ? (int)(end - p) : (int)strlen(p);
                for (int c = (s_cols - len) / 2, i = 0; i < len && c < s_cols; i++, c++) {
                    if (c >= 0) s_next[row * s_cols + c].cp = (unsigned char)p[i];
                }
                p += len + (end ? 1 : 0);
            }
            // The "needs you" mark, two rows above the text: only the mark, as
            // nothing of the session may show while locked.
            const int mark_row = (s_rows - lines) / 2 - 2, mark_col = (s_cols - 3) / 2;
            if (s_wanted && mark_row >= 0) {
                const char *m = STATUS_WANTED;
                for (int c = mark_col; *m && c < s_cols; c++) {
                    s_next[mark_row * s_cols + c] = (cell_t){.cp = render_utf8(&m), .fg = rgb565(CALL_FG), .bg = rgb565(CALL_BG)};
                }
            }
        }
    } else if (terminal_changed) {
        term_cursor_t cur;
        term_snapshot(s_next, &cur);
        if (cur.visible && cur.col < s_cols) s_next[cur.row * s_cols + cur.col].attr |= cur.shape << CURSOR_SHIFT;
    }
    build_status(s_next + s_rows * s_cols);
    for (int r = terminal_changed ? 0 : s_rows; r <= s_rows; r++) {
        const int y = r == s_rows ? SCREEN_H - s_font.h : r * s_font.h;
        for (int c = 0; c < s_cols; c++) {
            const int i = r * s_cols + c;
            if (same(&s_next[i], &s_shown[i])) continue;
            s_shown[i] = s_next[i];
            render_cell(s_fb, s_flip, &s_font, x0 + c * s_font.w, y, &s_next[i], s_next[i].attr >> CURSOR_SHIFT);
            mark(x0 + c * s_font.w, s_font.w);
        }
    }
    if (s_dirty_hi > s_dirty_lo) { // C2M: from the cache to memory
        esp_cache_msync(s_fb + s_dirty_lo * PANEL_W, (size_t)(s_dirty_hi - s_dirty_lo) * PANEL_W * 2,
                        ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    }
}

// The drawing task. A FreeRTOS task is a function that runs on its own, like a
// thread, and never returns. xTaskDelayUntil() sleeps until 16 ms after the
// last wake-up, so the rounds keep their pace however long drawing took.
static void screen_task(void *arg)
{
    uint32_t seen = 0;
    int64_t slowest = 0;
    for (TickType_t t = xTaskGetTickCount();; xTaskDelayUntil(&t, pdMS_TO_TICKS(16))) {
        const uint32_t gen = term_generation(); // read first: a later change triggers another round
        xSemaphoreTake(s_lock, portMAX_DELAY);
        const int64_t t0 = esp_timer_get_time();
        draw(gen != seen);
        const int64_t us = esp_timer_get_time() - t0;
        set_backlight(); // the lock screen dims after a while without keys
        xSemaphoreGive(s_lock);
        seen = gen;
        if (us > slowest) {
            slowest = us;
            ESP_LOGI(TAG, "Slowest redraw so far: %d us", (int)us);
        }
    }
}

/* ---- API --------------------------------------------------------------------- */
// Start the panel, read the saved font, flip and brightness, set up the
// terminal, and start the drawing task. False: the screen can't be used.
bool screen_start(void)
{
    // Board version 3 (ST7121 panel) needs a slightly slower DSI link; it is
    // recognised by its extra I2C address, which answers once the LCD's reset
    // line is released.
    bsp_feature_enable(BSP_FEATURE_LCD, true);
    bsp_feature_enable(BSP_FEATURE_TOUCH, true);
    vTaskDelay(pdMS_TO_TICKS(200));
    const bool st7121 = i2c_master_probe(bsp_i2c_get_handle(), 0x28, 100) == ESP_OK;
    const bsp_display_config_t cfg = {.dsi_bus.lane_bit_rate_mbps = st7121 ? 965 : BSP_LCD_MIPI_DSI_LANE_BITRATE_MBPS};
    esp_lcd_panel_handle_t panel;
    esp_lcd_panel_io_handle_t io;
    // ESP-IDF functions return an esp_err_t: ESP_OK, or a code that says what
    // went wrong. Here any failure means there is no screen.
    if (bsp_display_new(&cfg, &panel, &io) != ESP_OK) return false;
    // What the panel shows when its data stops, as in a crash or a restart:
    // black. The chip's own default is 0x3fff, a glaring cyan. ESP-IDF has no
    // function for this, so it is written straight into the register of the
    // MIPI-DSI bridge (the hardware that streams the frame buffer to the panel).
    MIPI_DSI_BRIDGE.dpi_rsv_dpi_data.val = 0;
    mipi_dsi_brg_ll_update_dpi_config(&MIPI_DSI_BRIDGE);
    if (esp_lcd_dpi_panel_get_frame_buffer(panel, 1, (void **)&s_fb) != ESP_OK) return false;
    esp_lcd_panel_disp_on_off(panel, true);

    s_lock = xSemaphoreCreateMutex();
    const size_t n = (TERM_MAX_ROWS + 1) * TERM_MAX_COLS;
    // heap_caps_calloc() says which memory to use: these go to PSRAM, so the
    // scarce internal RAM is left for what needs it (stacks, Wi-Fi buffers).
    s_next = heap_caps_calloc(n, sizeof(cell_t), MALLOC_CAP_SPIRAM);
    s_shown = heap_caps_calloc(n, sizeof(cell_t), MALLOC_CAP_SPIRAM);
    s_flip = setting_get_int("flip", 0);
    s_brightness = setting_get_int("bright", 70);
    if (s_brightness > 100) s_brightness = 100; // the same limits as the keys
    if (s_brightness < 5) s_brightness = 5;
    int f = setting_get_int("font", 1);
    use_font(f >= 0 && f < N_FONTS ? f : 1);
    if (!s_lock || !s_next || !s_shown || !term_init(s_rows, s_cols)) return false;
    draw(true);
    set_backlight();
    ESP_LOGI(TAG, "%d x %d characters, %s panel", s_cols, s_rows, st7121 ? "ST7121" : "other");
    // The drawing task: 6 KB of stack (in ESP-IDF stack sizes are in bytes),
    // priority 6 (higher runs first: above the shell's 5, below the keyboard's
    // 7), and pinned to core 1 of the two, away from the console on core 0.
    return xTaskCreatePinnedToCore(screen_task, "screen", 6144, NULL, 6, NULL, 1) == pdPASS;
}

bool screen_font_step(int step, bool *saved)
{
    const int f = s_font_index + step;
    if (f < 0 || f >= N_FONTS) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    use_font(f);
    term_resize(s_rows, s_cols);
    xSemaphoreGive(s_lock);
    const bool ok = setting_set_int("font", f);
    if (saved) *saved = ok;
    return true;
}

const char *screen_font_name(void) { return FONT_NAMES[s_font_index]; }

// The lock screen (shell.c) puts its text here; see app.h.
void screen_cover(const char *text)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool was = s_cover[0];
    snprintf(s_cover, sizeof(s_cover), "%s", text ? text : "");
    s_cover_changed = true;
    if (was && !s_cover[0]) s_redraw_all = true; // the terminal's picture is drawn from scratch
    if (!was && s_cover[0]) s_cover_since_ms = now_ms();
    set_backlight(); // dimmed as the lock screen comes up, the user's brightness again as it goes
    xSemaphoreGive(s_lock);
}

// For touch.c, which turns finger positions into lines.
bool screen_view(bool *flip, int *cell_h)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *flip = s_flip;
    *cell_h = s_font.h;
    const bool open = !s_cover[0];
    xSemaphoreGive(s_lock);
    return open;
}

bool screen_flip(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_flip = !s_flip;
    s_redraw_all = true;
    xSemaphoreGive(s_lock);
    return setting_set_int("flip", s_flip);
}

// Called from the keyboard task (Ctrl+Alt+Up/Down). Kept between 5 and 100 %,
// the same limits screen_start() applies to the saved value. On the lock
// screen the key itself counts as a key press, so the screen is lit and shows
// the new brightness; it dims to a tenth of that later.
int screen_brightness(int delta)
{
    xSemaphoreTake(s_lock, portMAX_DELAY); // the drawing task sets the backlight too
    s_brightness += delta;
    if (s_brightness > 100) s_brightness = 100;
    if (s_brightness < 5) s_brightness = 5;
    const int b = s_brightness;
    set_backlight();
    xSemaphoreGive(s_lock);
    setting_set_int("bright", b);
    return b;
}

// The label at the left of the status bar: ssh.c sets the session's, and ""
// brings back "tab5".
void status_left(const char *text) { snprintf(s_left, sizeof(s_left), "%s", text); }
