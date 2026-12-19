// Stand-in for ESP-IDF's esp_cache.h on the PC tests (see test/stubs/stubs.h):
// pushing what the CPU wrote out of its cache to memory, which screen.c must do
// before the display hardware can see it. The test fakes the function (and
// notes which part of the frame buffer was pushed).
#pragma once

#include <stddef.h>

#include "esp_bit_defs.h"
#include "esp_err.h"

#define ESP_CACHE_MSYNC_FLAG_UNALIGNED BIT(1)
#define ESP_CACHE_MSYNC_FLAG_DIR_C2M   BIT(2)

esp_err_t esp_cache_msync(void *addr, size_t size, int flags);
