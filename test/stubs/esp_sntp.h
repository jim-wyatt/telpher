// Stand-in for ESP-IDF's esp_sntp.h on the PC tests (see test/stubs/stubs.h).
#pragma once

#include <sys/time.h>

typedef enum {
    SNTP_SYNC_STATUS_RESET,
    SNTP_SYNC_STATUS_COMPLETED,
    SNTP_SYNC_STATUS_IN_PROGRESS,
} sntp_sync_status_t;

void sntp_set_sync_status(sntp_sync_status_t status);
// The SNTP client calls this with each answer it accepts. ESP-IDF's is weak;
// the app's own replaces it (net.c), and that is what a test calls.
void sntp_sync_time(struct timeval *tv);
