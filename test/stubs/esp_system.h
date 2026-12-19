// Stand-in for ESP-IDF's esp_system.h on the PC tests (see test/stubs/stubs.h).
#pragma once

void esp_restart(void) __attribute__((noreturn)); // calls stub_on_restart
const char *esp_get_idf_version(void);
