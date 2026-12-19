// Stand-in for ESP-IDF's esp_chip_info.h on the PC tests (see test/stubs/stubs.h).
#pragma once

#include <stdint.h>

typedef struct {
    int model;
    uint32_t features;
    uint16_t revision; // 100 * major + minor
    uint8_t cores;
} esp_chip_info_t;

void esp_chip_info(esp_chip_info_t *out);
