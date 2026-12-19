// Stand-in for ESP-IDF's esp_lcd_mipi_dsi.h on the PC tests (see
// test/stubs/stubs.h): the frame buffer of a MIPI-DSI panel. The test fakes the
// function, and with it the frame buffer.
#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "esp_lcd_types.h"

esp_err_t esp_lcd_dpi_panel_get_frame_buffer(esp_lcd_panel_handle_t dpi_panel, uint32_t fb_num,
                                             void **fb0, ...);
