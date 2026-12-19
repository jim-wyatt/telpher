/*
 * The touch panel: drag a finger up and down to scroll through the history,
 * tap to go back to the live screen. That is all touch does: it never types,
 * and it doesn't keep the Tab5 from locking itself (only keys do,
 * keys_idle_ms()), so a touch in a pocket can't keep it unlocked. The one
 * thing it may send to a session is mouse-wheel turns, to a full-screen
 * program that asked for the mouse (term_scroll_at()).
 *
 * The panel's controller sits on the board's internal I2C bus (address 0x55 on
 * the ST7123 / ST712x of newer Tab5s, 0x14 for the GT911 of the first ones);
 * the BSP knows which and gives us an esp_lcd_touch handle. It is polled, not
 * read on its interrupt line: the first board version has that line tied low
 * for the GT911 to work at all. 50 times a second while a finger is on the
 * glass, 20 times while not.
 *
 * Works with: gesture.c (what a touch means, tested on the PC), screen.c
 * (flip, font size, lock screen), term.c (term_scroll_at(), with its own
 * lock, as the keyboard's scroll keys use the terminal too). In
 * docs/how-it-works.md this is `main/touch.c`.
 */
#include "app.h"
#include "bsp/m5stack_tab5.h"
#include "bsp/touch.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gesture.h"

static const char *TAG = "touch";

static void touch_task(void *arg)
{
    esp_lcd_touch_handle_t tp = NULL;
    if (bsp_touch_new(NULL, &tp) != ESP_OK || !tp) {
        ESP_LOGW(TAG, "No touch panel: scrolling only with the keys");
        vTaskDelete(NULL);
    }
    gesture_t g = {0};
    for (;;) {
        bool flip;
        int cell_h;
        if (!screen_view(&flip, &cell_h)) { // the lock screen is up: touch does nothing at all
            g = (gesture_t){0};
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        esp_lcd_touch_point_data_t p[2];
        uint8_t n = 0;
        // A failed read counts as no finger: it ends a touch rather than leaving it hanging.
        if (esp_lcd_touch_read_data(tp) != ESP_OK || esp_lcd_touch_get_data(tp, p, &n, 2) != ESP_OK) n = 0;
        const gesture_out_t out = gesture_feed(&g, n, n ? p[0].x : 0, n ? p[0].y : 0, flip, cell_h, esp_timer_get_time() / 1000);
        if (out.lines) {
            int rows, cols, row, col;
            term_get_size(&rows, &cols);
            gesture_cell(&g, cell_h, cols, &row, &col);
            term_scroll_at(out.lines, row, col);
        }
        if (out.tap && term_scroll_offset() > 0) term_scroll(-TERM_SCROLLBACK); // back to the live screen
        vTaskDelay(pdMS_TO_TICKS(g.down ? 20 : 50));
    }
}

// 3 KB of stack: the driver's reading (a 70-byte report) and, at worst, one
// log line. board_log_stacks() shows how much of it was ever used. Priority 5,
// as the shell: scrolling may wait for drawing (6) and keys (7).
void touch_start(void)
{
    if (xTaskCreate(touch_task, "touch", 3072, NULL, 5, NULL) != pdPASS) ESP_LOGE(TAG, "Not enough memory for the touch task");
}
