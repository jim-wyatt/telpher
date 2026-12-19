// Stand-in for ESP-IDF's esp_partition.h on the PC tests (see test/stubs/stubs.h).
#pragma once

#include <stdint.h>

typedef struct {
    uint32_t address; // where it begins in the flash
    uint32_t size;    // in bytes
    char label[17];   // its name in partitions.csv, such as "ota_0"
} esp_partition_t;
