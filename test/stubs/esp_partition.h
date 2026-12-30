// Stand-in for ESP-IDF's esp_partition.h on the PC tests (see test/stubs/stubs.h).
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    uint32_t address; // where it begins in the flash
    uint32_t size;    // in bytes
    char label[17];   // its name in partitions.csv, such as "ota_0"
} esp_partition_t;

// Faked by the test that needs it (test/update_unit.c), as esp_ota_ops.h's
esp_err_t esp_partition_read(const esp_partition_t *partition, size_t src_offset, void *dst,
                             size_t size);
