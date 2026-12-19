// Stand-in for ESP-IDF's esp_lcd_panel_ops.h on the PC tests (see
// test/stubs/stubs.h). The test fakes the function.
#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "esp_lcd_types.h"

esp_err_t esp_lcd_panel_disp_on_off(esp_lcd_panel_handle_t panel, bool on_off);
