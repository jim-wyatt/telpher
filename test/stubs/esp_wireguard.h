// Stand-in for the WireGuard library's esp_wireguard.h (esphome/wireguard) on
// the PC tests (see test/stubs/stubs.h): its configuration and calls, with the
// library's names. The endpoint's address, which only the library uses, is
// left out. The test fakes the calls.
#pragma once

#include <stdint.h>
#include <time.h>

#include "esp_err.h"

#define ESP_ERR_RETRY 0x201 // still looking up the endpoint's name: try again (esp_wireguard_err.h)

typedef struct {
    const char *private_key; // base64
    uint16_t listen_port;
    uint32_t fw_mark;
    const char *public_key; // the peer's, base64
    const char *preshared_key;
    const char *address; // ours in the tunnel
    const char *netmask;
    const char *endpoint; // the peer's address or name
    uint16_t port;
    uint16_t persistent_keepalive;
} wireguard_config_t;
#define ESP_WIREGUARD_CONFIG_DEFAULT() {.port = 51820}

struct netif;
typedef struct {
    wireguard_config_t *config;
    struct netif *netif; // set once the tunnel's interface is up
    struct netif *netif_default;
} wireguard_ctx_t;

esp_err_t esp_wireguard_init(wireguard_config_t *config, wireguard_ctx_t *ctx);
esp_err_t esp_wireguard_connect(wireguard_ctx_t *ctx);
esp_err_t esp_wireguard_add_allowed_ip(const wireguard_ctx_t *ctx, const char *allowed_ip,
                                       const char *allowed_ip_mask);
esp_err_t esp_wireguard_peer_is_up(const wireguard_ctx_t *ctx); // ESP_OK: a handshake came back
esp_err_t esp_wireguard_disconnect(wireguard_ctx_t *ctx);
