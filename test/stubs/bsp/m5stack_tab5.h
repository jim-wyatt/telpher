// Stand-in for the board support's bsp/m5stack_tab5.h on the PC tests (see
// test/stubs/stubs.h): what net.c uses to power the ESP32-C6 and switch the
// antenna. The test fakes the functions.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

typedef enum {
    BSP_FEATURE_LCD,
    BSP_FEATURE_TOUCH,
    BSP_FEATURE_SD,
    BSP_FEATURE_SPEAKER,
    BSP_FEATURE_BATTERY,
    BSP_FEATURE_WIFI
} bsp_feature_t;
esp_err_t bsp_feature_enable(bsp_feature_t feature, bool enable);

typedef struct esp_io_expander_s *esp_io_expander_handle_t;
typedef enum { IO_EXPANDER_INPUT, IO_EXPANDER_OUTPUT } esp_io_expander_dir_t;
#define IO_EXPANDER_PIN_NUM_0 (1ULL << 0)
esp_io_expander_handle_t bsp_io_expander_init(void); // NULL: none
esp_err_t esp_io_expander_set_dir(esp_io_expander_handle_t handle, uint32_t pin_num_mask,
                                  esp_io_expander_dir_t direction);
esp_err_t esp_io_expander_set_level(esp_io_expander_handle_t handle, uint32_t pin_num_mask,
                                    uint8_t level);
