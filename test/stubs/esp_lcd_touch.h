// Stand-in for the esp_lcd_touch component's esp_lcd_touch.h on the PC tests
// (see test/stubs/stubs.h): reading a touch panel, as touch.c does. The test
// fakes the functions, and with them the panel and the finger on it.
#pragma once

#include <stdint.h>

#include "esp_err.h"

typedef struct esp_lcd_touch_s *esp_lcd_touch_handle_t;
typedef struct {
    uint8_t track_id;
    uint16_t x, y, strength;
} esp_lcd_touch_point_data_t;

esp_err_t esp_lcd_touch_read_data(esp_lcd_touch_handle_t tp); // ask the controller
// What the last read found: up to max points, and how many in *n.
esp_err_t esp_lcd_touch_get_data(esp_lcd_touch_handle_t tp, esp_lcd_touch_point_data_t *data,
                                 uint8_t *n, uint8_t max);
