/*
 * The screen, without LVGL.
 *
 * The BSP starts the panel; after that we own its frame buffer (720 x 1280
 * RGB565 in PSRAM, which the display hardware reads out continuously). A
 * task looks 60 times a second whether the terminal changed, compares every
 * character cell with what is already on the glass, and redraws only the
 * cells that differ. Typing a letter touches two cells, not a megapixel.
 *
 * The CPU writes through its cache, so after drawing the touched part is
 * pushed out to PSRAM with esp_cache_msync(); otherwise the display would
 * keep showing old pixels.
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
#include "vpn.h"

static const char *TAG = "screen";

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
static volatile bool s_redraw_all;
static cell_t *s_next, *s_shown;      // wanted / on the glass, rows + 1 for the status bar
static SemaphoreHandle_t s_lock;      // font and flip changes vs. the drawing task
static char s_left[110];
static int s_dirty_lo, s_dirty_hi;    // frame-buffer lines touched in this round

#define CURSOR_SHIFT 4                // the cursor shape is kept in the cell's attr

static void mark(int x, int w)
{
    const int a = s_flip ? x : PANEL_H - x - w, b = a + w;
    if (a < s_dirty_lo) s_dirty_lo = a;
    if (b > s_dirty_hi) s_dirty_hi = b;
}

static void use_font(int index)
{
    s_font_index = index;
    font_open(&s_font, FONTS[index]);
    s_cols = SCREEN_W / s_font.w;
    s_rows = SCREEN_H / s_font.h - 1; // the last row is the status bar
    s_redraw_all = true;
}

/* ---- Status bar ----------------------------------------------------------- */
static void put_text(cell_t *row, int col, const char *s, uint32_t color)
{
    while (*s && col < s_cols) {
        uint32_t cp = (unsigned char)*s++;
        if (cp >= 0xe0) { cp = (cp & 15) << 12 | (s[0] & 63) << 6 | (s[1] & 63); s += 2; }
        else if (cp >= 0xc0) { cp = (cp & 31) << 6 | (s[0] & 63); s += 1; }
        row[col++] = (cell_t){.cp = cp, .fg = rgb565(color), .bg = rgb565(0x1c2833)};
    }
}

static int text_width(const char *s)
{
    int n = 0;
    for (; *s; s++) n += (*s & 0xc0) != 0x80;
    return n;
}

static void build_status(cell_t *row)
{
    static battery_t bat;
    static net_info_t net;
    static int64_t next_us;
    if (esp_timer_get_time() >= next_us) { // these ask other chips: once a second is plenty
        next_us = esp_timer_get_time() + 1000000;
        bat = board_battery();
        net = net_info();
    }
    for (int c = 0; c < s_cols; c++) row[c] = (cell_t){.cp = ' ', .fg = 0, .bg = rgb565(0x1c2833)};

    char t[64];
    put_text(row, 1, s_left[0] ? s_left : "tab5", 0xff7043);

    // Middle: what the keyboard is doing
    const shift_state_t sh = keymap_shift();
    const uint8_t mods = keymap_mods();
    const int back = term_scroll_offset();
    snprintf(t, sizeof(t), "%s%s%s%s", sh == SHIFT_LOCK ? " CAPS" : sh != SHIFT_OFF ? " Shift" : "",
             mods & MOD_CTRL ? " Ctrl" : "", mods & MOD_ALT ? " Alt" : "", keymap_sym() ? " Sym" : "");
    if (back) snprintf(t, sizeof(t), " ↑ %d lines back", back);
    put_text(row, s_cols / 2 - text_width(t) / 2, t, 0xf2c45a);

    // Right, from the edge inwards: clock, battery, Wi-Fi
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    int col = s_cols - 6;
    snprintf(t, sizeof(t), "%02d:%02d", tm.tm_hour, tm.tm_min);
    put_text(row, col, t, 0xffffff);
    if (bat.valid) {
        snprintf(t, sizeof(t), "%s%d%%", bat.charging ? "+" : "", bat.percent);
        col -= text_width(t) + 2;
        put_text(row, col, t, bat.charging ? 0x6fd88b : bat.percent < 15 ? 0xff6b6b : 0xc9d1d9);
    }
    const char *w = net.state == NET_UP ? net.ssid : net.state == NET_STARTING || net.state == NET_JOINING ? "Wi-Fi..." : "no Wi-Fi";
    col -= text_width(w) + 2;
    put_text(row, col, w, net.state == NET_UP ? 0x5ea8ff : 0x9aa5b1);
    if (vpn_state() != VPN_NONE) put_text(row, col - 5, "VPN", vpn_state() == VPN_UP ? 0x6fd88b : 0x9aa5b1);
}

/* ---- Drawing task ----------------------------------------------------------- */
static bool same(const cell_t *a, const cell_t *b)
{
    return a->cp == b->cp && a->fg == b->fg && a->bg == b->bg && a->attr == b->attr;
}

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
    if (terminal_changed) {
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
    if (s_dirty_hi > s_dirty_lo) {
        esp_cache_msync(s_fb + s_dirty_lo * PANEL_W, (size_t)(s_dirty_hi - s_dirty_lo) * PANEL_W * 2,
                        ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    }
}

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
        xSemaphoreGive(s_lock);
        seen = gen;
        if (us > slowest) {
            slowest = us;
            ESP_LOGI(TAG, "Slowest redraw so far: %d us", (int)us);
        }
    }
}

/* ---- API --------------------------------------------------------------------- */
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
    if (bsp_display_new(&cfg, &panel, &io) != ESP_OK) return false;
    // What the panel shows when its data stops, as in a crash or a restart:
    // black. The chip's own default is 0x3fff, a glaring cyan.
    MIPI_DSI_BRIDGE.dpi_rsv_dpi_data.val = 0;
    mipi_dsi_brg_ll_update_dpi_config(&MIPI_DSI_BRIDGE);
    if (esp_lcd_dpi_panel_get_frame_buffer(panel, 1, (void **)&s_fb) != ESP_OK) return false;
    esp_lcd_panel_disp_on_off(panel, true);

    s_lock = xSemaphoreCreateMutex();
    const size_t n = (TERM_MAX_ROWS + 1) * TERM_MAX_COLS;
    s_next = heap_caps_calloc(n, sizeof(cell_t), MALLOC_CAP_SPIRAM);
    s_shown = heap_caps_calloc(n, sizeof(cell_t), MALLOC_CAP_SPIRAM);
    s_flip = setting_get_int("flip", 0);
    s_brightness = setting_get_int("bright", 70);
    int f = setting_get_int("font", 1);
    use_font(f >= 0 && f < N_FONTS ? f : 1);
    if (!s_lock || !s_next || !s_shown || !term_init(s_rows, s_cols)) return false;
    draw(true);
    bsp_display_brightness_set(s_brightness);
    ESP_LOGI(TAG, "%d x %d characters, %s panel", s_cols, s_rows, st7121 ? "ST7121" : "other");
    return xTaskCreatePinnedToCore(screen_task, "screen", 6144, NULL, 6, NULL, 1) == pdPASS;
}

bool screen_font_step(int step)
{
    const int f = s_font_index + step;
    if (f < 0 || f >= N_FONTS) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    use_font(f);
    term_resize(s_rows, s_cols);
    xSemaphoreGive(s_lock);
    setting_set_int("font", f);
    return true;
}

const char *screen_font_name(void) { return FONT_NAMES[s_font_index]; }

void screen_flip(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_flip = !s_flip;
    s_redraw_all = true;
    xSemaphoreGive(s_lock);
    setting_set_int("flip", s_flip);
}

int screen_brightness(int delta)
{
    s_brightness += delta;
    if (s_brightness > 100) s_brightness = 100;
    if (s_brightness < 5) s_brightness = 5;
    bsp_display_brightness_set(s_brightness);
    setting_set_int("bright", s_brightness);
    return s_brightness;
}

void status_left(const char *text) { snprintf(s_left, sizeof(s_left), "%s", text); }
