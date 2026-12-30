// Stand-in for ESP-IDF's esp_heap_caps.h on the PC tests (see test/stubs/stubs.h).
#pragma once

#include <stddef.h>
#include <stdint.h>

#define MALLOC_CAP_8BIT     (1 << 2)
#define MALLOC_CAP_SPIRAM   (1 << 10)
#define MALLOC_CAP_INTERNAL (1 << 11)

size_t heap_caps_get_free_size(uint32_t caps);
void *heap_caps_calloc(size_t n, size_t size, uint32_t caps); // calloc(); NULL if stub_heap_fails
void heap_caps_free(void *p);
