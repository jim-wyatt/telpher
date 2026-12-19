// Stand-in for ESP-IDF's esp_netif.h on the PC tests (see test/stubs/stubs.h).
// The address types and macros are ESP-IDF's; the test fakes the functions.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_event.h"

typedef struct esp_netif_obj esp_netif_t;
typedef struct {
    uint32_t addr; // in network order, as on the board
} esp_ip4_addr_t;
typedef struct {
    esp_ip4_addr_t ip, netmask, gw;
} esp_netif_ip_info_t;

#define IPSTR                              "%d.%d.%d.%d"
#define esp_ip4_addr_get_byte(ipaddr, idx) (((const uint8_t *)(&(ipaddr)->addr))[idx])
#define IP2STR(ipaddr)                                                                       \
    (uint16_t) esp_ip4_addr_get_byte(ipaddr, 0), (uint16_t)esp_ip4_addr_get_byte(ipaddr, 1), \
        (uint16_t)esp_ip4_addr_get_byte(ipaddr, 2), (uint16_t)esp_ip4_addr_get_byte(ipaddr, 3)

extern const esp_event_base_t IP_EVENT;
typedef enum { IP_EVENT_STA_GOT_IP, IP_EVENT_STA_LOST_IP } ip_event_t;
typedef struct {
    esp_netif_t *esp_netif;
    esp_netif_ip_info_t ip_info;
    bool ip_changed;
} ip_event_got_ip_t;

esp_err_t esp_netif_init(void);
esp_netif_t *esp_netif_create_default_wifi_sta(void);

// Runs fn in the TCP/IP task and returns what it returned.
typedef esp_err_t (*esp_netif_callback_fn)(void *ctx);
esp_err_t esp_netif_tcpip_exec(esp_netif_callback_fn fn, void *ctx);
