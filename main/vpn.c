/*
 * A WireGuard tunnel to one fixed peer (a "hub").
 *
 * WireGuard is a small VPN: both sides know each other's public key, and
 * everything between them is encrypted UDP. The Tab5 calls out to the hub, so
 * this works from any Wi-Fi without opening ports anywhere. Only addresses in
 * the hub's network go through the tunnel; the rest uses Wi-Fi as before.
 *
 * Each side has a key pair on Curve25519 (X25519): the private half never
 * leaves the device, the public half is what you copy to the other side.
 * There are no passwords and no accounts: a packet that doesn't come from the
 * one known key is dropped.
 *
 * Needs the right time: handshakes carry a timestamp that must never go
 * backwards (that is how the hub spots replayed ones). The RTC takes care.
 * (The RTC is the clock chip with its own battery, board.c; clock_rule.c
 * decides which network time it may take.)
 *
 * Settings, in NVS namespace "vpn" (NVS is ESP-IDF's key-value store in a
 * flash partition of its own; board.c has setting_get() and setting_set()):
 *   priv      our private key, made here and never shown (see vault.c)
 *   psk       a preshared key, if the hub has one for us: a secret like priv
 *   addr      our address in the tunnel, e.g. 192.0.2.5
 *   peer      the hub's public key
 *   endpoint  where the hub is, host:port
 *   net       what is reached through it, e.g. 192.0.2.0/24
 *
 * The library (esphome/wireguard) works inside lwIP, so its functions have to
 * run in the TCP/IP task: that is what esp_netif_tcpip_exec() is for.
 * lwIP is the TCP/IP stack in ESP-IDF. It runs in a FreeRTOS task of its own
 * (a task is a thread), and most of its functions must not be called from
 * any other task at the same time.
 *
 * A preshared key is 32 random bytes that both sides know (`wg genpsk` makes
 * one). WireGuard mixes it into the handshake, so traffic recorded today stays
 * unreadable even if Curve25519 falls to a quantum computer one day: the
 * same margin ML-KEM gives SSH. It is optional, and both sides must agree: if
 * the Tab5's [Peer] section on the hub has a PresharedKey, the Tab5 needs the
 * same one; if not, the Tab5 must not have one either.
 *
 * Works with: shell.c (the `vpn` command calls vpn_set() and friends), vault.c
 * (the private key and the preshared key), net.c (is the Wi-Fi up?), ssh.c and
 * update.c (is a host reached through the tunnel?). docs/how-it-works.md,
 * "WireGuard", lists three build settings without which the tunnel connects
 * but carries nothing.
 */
#include "vpn.h"

#include <netdb.h>
#include <sodium.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_wireguard.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "vault.h"

static const char *TAG = "vpn";

#define KEY_B64      45 // 32 bytes in base64, with the NUL
#define ENDPOINT_MAX 80 // "host:port" as saved, with the NUL: load() reads no more
#define NETWORK_MAX  24 // "192.0.2.0/24" as saved, with the NUL
static char s_priv[KEY_B64], s_peer[KEY_B64], s_addr[16], s_host[64], s_net[16], s_mask[16];
static char s_psk[KEY_B64]; // the preshared key; "": there is none
static wireguard_config_t s_cfg;
static wireguard_ctx_t s_ctx;
// Written by vpn_task, read by others: volatile so each read is fresh.
static volatile vpn_state_t s_state = VPN_NONE;
// Set by any task, taken (read and cleared in one step) by vpn_task.
static atomic_bool s_restart;

// A WireGuard key as people copy it: 32 bytes in base64, 44 characters.
static bool valid_key(const char *b64)
{
    unsigned char raw[33];
    size_t n = 0;
    return strlen(b64) == KEY_B64 - 1 &&
           sodium_base642bin(raw, sizeof(raw), b64, KEY_B64 - 1, NULL, &n, NULL, sodium_base64_VARIANT_ORIGINAL) == 0 && n == 32;
}

// The public half is worked out from the private one each time, so only the
// private key is stored. The copies on the stack are wiped before returning.
bool vpn_public_key(char *out, size_t cap)
{
    unsigned char priv[32], pub[32];
    char b64[KEY_B64];
    size_t n = 0;
    const secret_t have = secret_get("vpn", "priv", b64, sizeof(b64));
    if (have == SECRET_NONE) {
        esp_fill_random(priv, sizeof(priv)); // the ESP32-P4's hardware noise source is always on
        priv[0] &= 248;                      // the shape every X25519 key has
        priv[31] = (priv[31] & 127) | 64;
        sodium_bin2base64(b64, sizeof(b64), priv, 32, sodium_base64_VARIANT_ORIGINAL);
        if (!secret_set("vpn", "priv", b64)) return false;
    } else if (have != SECRET_OK || sodium_base642bin(priv, sizeof(priv), b64, strlen(b64), NULL, &n, NULL, sodium_base64_VARIANT_ORIGINAL) != 0 || n != 32) {
        return false;
    }
    const bool ok = crypto_scalarmult_curve25519_base(pub, priv) == 0;
    if (ok) sodium_bin2base64(out, cap, pub, 32, sodium_base64_VARIANT_ORIGINAL);
    sodium_memzero(priv, sizeof(priv));
    sodium_memzero(b64, sizeof(b64));
    return ok;
}

// The preshared key is a secret like our private key: behind the passphrase,
// if there is one. Checked before it is saved, so that a typing error can't
// stop a tunnel that worked.
bool vpn_set_psk(const char *psk)
{
    if (psk && !valid_key(psk)) return false;
    if (!secret_set("vpn", "psk", psk)) return false;
    vpn_restart();
    return true;
}

// Whether there is one, never what it is. One that isn't a key any more counts
// as damaged: the tunnel waits for a new one rather than go without it.
secret_t vpn_psk(void)
{
    char b64[KEY_B64];
    secret_t r = secret_get("vpn", "psk", b64, sizeof(b64));
    if (r == SECRET_OK && !valid_key(b64)) r = SECRET_BAD;
    sodium_memzero(b64, sizeof(b64));
    return r;
}

// "192.0.2.0/24" -> address and mask
static bool parse_net(const char *text, char net[16], char mask[16])
{
    unsigned a, b, c, d, bits;
    char extra;
    if (sscanf(text, "%u.%u.%u.%u/%u%c", &a, &b, &c, &d, &bits, &extra) != 5 || (a | b | c | d) > 255 || bits < 1 || bits > 32) return false;
    const uint32_t m = 0xffffffffu << (32 - bits);
    snprintf(net, 16, "%u.%u.%u.%u", a, b, c, d);
    snprintf(mask, 16, "%u.%u.%u.%u", (unsigned)(m >> 24), (unsigned)(m >> 16 & 255), (unsigned)(m >> 8 & 255), (unsigned)(m & 255));
    return true;
}

// The only route into the tunnel is the network our own address is in: traffic
// for any other would leave over plain Wi-Fi, while we say it doesn't.
static bool same_net(const char *a, const char *b, const char *mask)
{
    struct in_addr x, y, m;
    return inet_aton(a, &x) && inet_aton(b, &y) && inet_aton(mask, &m) && (x.s_addr & m.s_addr) == (y.s_addr & m.s_addr);
}

bool vpn_valid(const char *address, const char *peer_key, const char *endpoint, const char *network)
{
    char net[16], mask[16];
    const char *colon = strrchr(endpoint, ':');
    // The port is digits and nothing else: "51820x" is a typing error, not 51820.
    const size_t digits = colon ? strspn(colon + 1, "0123456789") : 0;
    const unsigned long n =
        digits && !colon[1 + digits] ? strtoul(colon + 1, NULL, 10) : 0; // ULONG_MAX if too big
    const int port = n <= 65535 ? (int)n : 0;
    unsigned a, b, c, d;
    char extra;
    // A setting too long to be read back would be saved, and then never used.
    if (strlen(address) >= sizeof(s_addr) || strlen(endpoint) >= ENDPOINT_MAX ||
        strlen(network) >= NETWORK_MAX)
        return false;
    if (sscanf(address, "%u.%u.%u.%u%c", &a, &b, &c, &d, &extra) != 4 || (a | b | c | d) > 255 || !valid_key(peer_key) || port < 1 ||
        port > 65535 || colon - endpoint >= (int)sizeof(s_host) || !parse_net(network, net, mask)) return false;
    return same_net(address, net, mask);
}

// Everything is checked before anything is saved, so a typing error can't
// leave half a configuration behind.
bool vpn_set(const char *address, const char *peer_key, const char *endpoint, const char *network)
{
    char pub[KEY_B64];
    if (!vpn_valid(address, peer_key, endpoint, network) ||
        !vpn_public_key(pub, sizeof(pub)) || // make sure we have a key of our own
        !setting_set("vpn", "addr", address) || !setting_set("vpn", "peer", peer_key) ||
        !setting_set("vpn", "endpoint", endpoint) || !setting_set("vpn", "net", network))
        return false;
    vpn_restart();
    return true;
}

// Called only while no tunnel is running, so nothing reads s_cfg's keys while
// they are wiped and read again.
static vpn_state_t load(void) // VPN_WAITING: ready to connect
{
    char endpoint[ENDPOINT_MAX], network[NETWORK_MAX];
    // First, before any way out: keys that were removed (`vpn psk off`,
    // `passphrase forget`) must not stay in RAM because a later step fails.
    sodium_memzero(s_priv, sizeof(s_priv));
    sodium_memzero(s_psk, sizeof(s_psk));
    if (!setting_get("vpn", "addr", s_addr, sizeof(s_addr)) ||
        !setting_get("vpn", "peer", s_peer, sizeof(s_peer)) || !setting_get("vpn", "endpoint", endpoint, sizeof(endpoint)) ||
        !setting_get("vpn", "net", network, sizeof(network)) || !parse_net(network, s_net, s_mask) ||
        !same_net(s_addr, s_net, s_mask)) return VPN_NONE;
    char *colon = strrchr(endpoint, ':');
    if (!colon) return VPN_NONE;
    const secret_t key = secret_get("vpn", "priv", s_priv, sizeof(s_priv));
    if (key != SECRET_OK) return key == SECRET_LOCKED ? VPN_LOCKED : VPN_NONE;
    // A damaged preshared key is not left out: the hub would refuse us anyway,
    // and `vpn` says what is wrong.
    const secret_t psk = secret_get("vpn", "psk", s_psk, sizeof(s_psk));
    if (psk == SECRET_LOCKED || psk == SECRET_BAD || (psk == SECRET_OK && !valid_key(s_psk))) {
        sodium_memzero(s_priv, sizeof(s_priv)); // no tunnel: nothing needs them
        sodium_memzero(s_psk, sizeof(s_psk));
        return psk == SECRET_LOCKED ? VPN_LOCKED : VPN_NONE;
    }
    *colon = '\0';
    strlcpy(s_host, endpoint, sizeof(s_host));
    s_cfg = (wireguard_config_t)ESP_WIREGUARD_CONFIG_DEFAULT();
    s_cfg.private_key = s_priv;
    s_cfg.public_key = s_peer;
    // NULL: a handshake without one, as before there was a preshared key
    s_cfg.preshared_key = psk == SECRET_OK ? s_psk : NULL;
    s_cfg.address = s_addr;
    s_cfg.netmask = s_mask; // also the route: lwIP sends this network to the tunnel
    s_cfg.endpoint = s_host;
    s_cfg.port = atoi(colon + 1);
    s_cfg.persistent_keepalive = 25; // keeps the way back open through home and hotel routers
    return VPN_WAITING;
}

/* ---- These run in the TCP/IP task ------------------------------------------ */
// esp_netif_tcpip_exec() runs each in that task and waits for its esp_err_t.
static esp_err_t do_init(void *arg) { return esp_wireguard_init(&s_cfg, &s_ctx); }
static esp_err_t do_connect(void *arg)
{
    const esp_err_t err = esp_wireguard_connect(&s_ctx); // ESP_ERR_RETRY: still looking up the name
    return err != ESP_OK ? err : esp_wireguard_add_allowed_ip(&s_ctx, s_net, s_mask);
}
static esp_err_t do_disconnect(void *arg) { return esp_wireguard_disconnect(&s_ctx); }
static esp_err_t do_check(void *arg) { return esp_wireguard_peer_is_up(&s_ctx); }

// Looks once a second: start the tunnel when Wi-Fi, settings, key and time
// are all there, take it down when the Wi-Fi goes, and start it again after
// new settings or two minutes without an answer from the hub.
static void vpn_task(void *arg)
{
    bool running = false;
    int waiting = 0; // seconds without an answer
    for (;; vTaskDelay(pdMS_TO_TICKS(1000))) {
        const bool wifi = net_info().state == NET_UP;
        const bool restart = atomic_exchange(&s_restart, false);
        if (running && (restart || !wifi)) { // new settings, or the Wi-Fi underneath is gone
            esp_netif_tcpip_exec(do_disconnect, NULL);
            running = false;
        }
        if (!running) {
            s_state = load();
            // 1750000000 is June 2025: a clock before it was never set.
            if (s_state != VPN_WAITING || !wifi || time(NULL) < 1750000000) continue; // without the time there's no point
            memset(&s_ctx, 0, sizeof(s_ctx));
            esp_err_t err = esp_netif_tcpip_exec(do_init, NULL);
            for (int i = 0; err == ESP_OK && i < 20; i++) {
                err = esp_netif_tcpip_exec(do_connect, NULL);
                if (err != ESP_ERR_RETRY) break;
                vTaskDelay(pdMS_TO_TICKS(250));
                if (i < 19) err = ESP_OK; // still no address after 5 s: start all over, below
            }
            running = s_ctx.netif != NULL;
            waiting = 0;
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Could not start: %s", esp_err_to_name(err));
                s_restart = running; // half set up is no use: take it down and try again
                vTaskDelay(pdMS_TO_TICKS(4000));
            }
            continue;
        }
        const vpn_state_t now = esp_netif_tcpip_exec(do_check, NULL) == ESP_OK ? VPN_UP : VPN_WAITING;
        if (now != s_state) ESP_LOGI(TAG, "Tunnel to %s is %s", s_host, now == VPN_UP ? "up" : "down");
        s_state = now;
        waiting = now == VPN_UP ? 0 : waiting + 1;
        if (waiting >= 120) s_restart = true; // look the hub's name up again: it may have moved
    }
}

// Called once by main.c, before the console starts. libsodium is already set
// up by then (main.c).
void vpn_start(void)
{
    // 6 KB of stack, priority 4 (higher numbers run first when several tasks
    // are ready). The encryption itself runs in the TCP/IP task, not here.
    if (xTaskCreate(vpn_task, "vpn", 6144, NULL, 4, NULL) != pdPASS) s_state = VPN_FAILED;
}

vpn_state_t vpn_state(void) { return s_state; }
void vpn_restart(void) { s_restart = true; }

// A name is looked up first, which can take a moment (DNS).
bool vpn_covers(const char *host)
{
    char network[NETWORK_MAX], net[16], mask[16], ip[16];
    if (!setting_get("vpn", "net", network, sizeof(network)) || !parse_net(network, net, mask)) return false;
    struct in_addr a;
    if (!inet_aton(host, &a)) { // a name: what counts is where it leads
        const struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
        struct addrinfo *res = NULL;
        if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) return false;
        a = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
        freeaddrinfo(res);
    }
    return same_net(inet_ntoa_r(a, ip, sizeof(ip)), net, mask);
}

bool vpn_wait_up(unsigned timeout_ms)
{
    for (unsigned t = 0; t < timeout_ms && s_state != VPN_UP; t += 100) vTaskDelay(pdMS_TO_TICKS(100));
    return s_state == VPN_UP;
}
