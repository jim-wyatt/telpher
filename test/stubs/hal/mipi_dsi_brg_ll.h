// Stand-in for ESP-IDF's hal/mipi_dsi_brg_ll.h on the PC tests (see
// test/stubs/stubs.h): the two registers of the ESP32-P4's MIPI-DSI bridge that
// screen.c writes. The test defines MIPI_DSI_BRIDGE, so it can look at them.
#pragma once

#include <stdint.h>

typedef struct {
    union {
        uint32_t val;
    } dpi_rsv_dpi_data; // what the panel shows when no data comes
    struct {
        uint32_t dpi_config_update;
    } dpi_config_update;
} dsi_brg_dev_t;
extern dsi_brg_dev_t MIPI_DSI_BRIDGE;

static inline void mipi_dsi_brg_ll_update_dpi_config(dsi_brg_dev_t *dev)
{
    dev->dpi_config_update.dpi_config_update = 1;
}
