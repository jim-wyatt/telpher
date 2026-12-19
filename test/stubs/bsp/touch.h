// Stand-in for the board support's bsp/touch.h on the PC tests (see
// test/stubs/stubs.h): the touch panel, whichever of the Tab5's controllers it
// has. The test fakes the function.
#pragma once

#include "esp_lcd_touch.h"

typedef struct {
    void *dummy;
} bsp_touch_config_t;

esp_err_t bsp_touch_new(const bsp_touch_config_t *config, esp_lcd_touch_handle_t *touch);
