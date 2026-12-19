// Stand-in for ESP-IDF's esp_timer.h on the PC tests (see test/stubs/stubs.h).
#pragma once

#include <stdint.h>

int64_t esp_timer_get_time(void); // microseconds since the start: stub_now_us
