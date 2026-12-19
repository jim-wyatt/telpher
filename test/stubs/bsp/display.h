// Stand-in for the board support's bsp/display.h on the PC tests (see
// test/stubs/stubs.h): starting the panel and setting its backlight, as
// screen.c does. The test fakes the functions.
#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "esp_lcd_types.h"

#define BSP_LCD_MIPI_DSI_LANE_BITRATE_MBPS (1000)
typedef struct {
    struct {
        int phy_clk_src;
        uint32_t lane_bit_rate_mbps;
    } dsi_bus;
} bsp_display_config_t;

esp_err_t bsp_display_new(const bsp_display_config_t *config, esp_lcd_panel_handle_t *ret_panel,
                          esp_lcd_panel_io_handle_t *ret_io);
esp_err_t bsp_display_brightness_set(int brightness_percent);
