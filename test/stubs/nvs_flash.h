// Stand-in for ESP-IDF's nvs_flash.h on the PC tests (see test/stubs/stubs.h
// and nvs.h): starting the settings store, and erasing it. The test fakes both.
#pragma once

#include "esp_err.h"
#include "nvs.h"

esp_err_t nvs_flash_init(void);
esp_err_t nvs_flash_erase(void);
