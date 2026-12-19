// Stand-in for ESP-IDF's esp_random.h on the PC tests (see test/stubs/stubs.h).
#pragma once

#include <stddef.h>
#include <stdint.h>

void esp_fill_random(void *buf, size_t len); // the hardware's noise: the test's fake
uint32_t esp_random(void);                   // the same, one word
