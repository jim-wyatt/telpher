// Stand-in for ESP-IDF's esp_app_desc.h on the PC tests (see test/stubs/stubs.h).
#pragma once

typedef struct {
    char version[32]; // the app's version: "YYYYMMDD.HHMMSS" here (update.h)
    char date[16];    // __DATE__ of the build: "Dec 18 2026"
} esp_app_desc_t;

const esp_app_desc_t *esp_app_get_description(void); // of the running app
