// Stand-in for ESP-IDF's esp_err.h on the PC tests (see test/stubs/stubs.h).
// The codes are ESP-IDF's, so that a test reads like the board's log.
#pragma once

typedef int esp_err_t;

#define ESP_OK                      0
#define ESP_FAIL                    -1
#define ESP_ERR_NO_MEM              0x101
#define ESP_ERR_INVALID_ARG         0x102
#define ESP_ERR_INVALID_STATE       0x103
#define ESP_ERR_INVALID_SIZE        0x104
#define ESP_ERR_NOT_FOUND           0x105
#define ESP_ERR_INVALID_VERSION     0x10A
#define ESP_ERR_OTA_VALIDATE_FAILED 0x1503

const char *esp_err_to_name(esp_err_t code); // "ESP_ERR_NO_MEM" ...
