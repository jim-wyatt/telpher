// Stand-in for ESP-IDF's esp_netif_sntp.h on the PC tests (see test/stubs/stubs.h).
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

typedef struct esp_sntp_config {
    bool smooth_sync, server_from_dhcp, wait_for_sync, start;
    size_t num_of_servers;
    const char *servers[1];
} esp_sntp_config_t;
#define ESP_NETIF_SNTP_DEFAULT_CONFIG(server)                                            \
    {                                                                                    \
        .start = true, .wait_for_sync = true, .num_of_servers = 1, .servers = { server } \
    }

esp_err_t esp_netif_sntp_init(const esp_sntp_config_t *config);
