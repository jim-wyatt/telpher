// Stand-in for the board support's bsp/m5stack_tab5.h on the PC tests (see
// test/stubs/stubs.h): what net.c uses to power the ESP32-C6 and switch the
// antenna, board.c to reach the I2C bus and the charger, screen.c to start
// the panel (bsp/display.h), and voice.c to reach the microphones' chip. The test fakes the functions.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "bsp/display.h"
#include "driver/i2c_master.h"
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

esp_err_t bsp_i2c_init(void);
i2c_master_bus_handle_t bsp_i2c_get_handle(void);
#define BSP_I2C_NUM        1
#define CONFIG_BSP_I2S_NUM 1
#define BSP_I2S_SCLK       27
#define BSP_I2S_MCLK       30
#define BSP_I2S_LCLK       29
#define BSP_I2S_DSIN       28

typedef struct esp_io_expander_s *esp_io_expander_handle_t;
typedef enum { IO_EXPANDER_INPUT, IO_EXPANDER_OUTPUT } esp_io_expander_dir_t;
typedef enum {
    IO_EXPANDER_OUTPUT_MODE_PUSH_PULL,
    IO_EXPANDER_OUTPUT_MODE_OPEN_DRAIN
} esp_io_expander_output_mode_t;
#define IO_EXPANDER_PIN_NUM_0 (1ULL << 0)
#define IO_EXPANDER_PIN_NUM_1 (1ULL << 1)
#define IO_EXPANDER_PIN_NUM_2 (1ULL << 2)
#define IO_EXPANDER_PIN_NUM_3 (1ULL << 3)
#define IO_EXPANDER_PIN_NUM_4 (1ULL << 4)
#define IO_EXPANDER_PIN_NUM_5 (1ULL << 5)
#define IO_EXPANDER_PIN_NUM_6 (1ULL << 6)
#define IO_EXPANDER_PIN_NUM_7 (1ULL << 7)
esp_io_expander_handle_t bsp_io_expander_init(void);  // NULL: none
esp_io_expander_handle_t bsp_io_expander1_init(void); // the second one (charger); NULL: none
esp_err_t esp_io_expander_set_dir(esp_io_expander_handle_t handle, uint32_t pin_num_mask,
                                  esp_io_expander_dir_t direction);
esp_err_t esp_io_expander_set_level(esp_io_expander_handle_t handle, uint32_t pin_num_mask,
                                    uint8_t level);
esp_err_t esp_io_expander_set_output_mode(esp_io_expander_handle_t handle, uint32_t pin_num_mask,
                                          esp_io_expander_output_mode_t mode);
esp_err_t esp_io_expander_get_level(esp_io_expander_handle_t handle, uint32_t pin_num_mask,
                                    uint32_t *level_mask);
