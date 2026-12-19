/*
 * libFuzzer target: the WireGuard tunnel's settings (main/vpn.c). Built and
 * run by test/fuzz.sh, with the ESP-IDF stand-ins of test/stubs.
 *
 * Two ways in. `vpn set` takes what the owner types, and promises to check it
 * all before it saves anything: what it accepts must then start a tunnel with
 * exactly those values, and what it refuses must leave nothing behind. And
 * whoever has the Tab5 in hand can write anything into the saved settings
 * instead, which load() reads back at every start of the tunnel.
 *
 * The input: a byte of flags, then up to six texts, each ended by a 0 byte:
 * our address, the hub's key, the endpoint (host:port), the network, our
 * private key, and a host for vpn_covers().
 *   flags & 1   the first four go straight into the settings, as if written
 *               into flash, and load() reads them; else vpn_set() gets them
 *   flags & 2   our private key (the fifth) is stored; else there is none yet
 *               and vpn_set() makes one
 *   flags & 4   the vault is locked
 * The fake name lookup knows one name, "hub.test", at 192.0.2.1.
 */
#include <netdb.h>
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_wireguard.h"
#include "lwip/sockets.h"
#include "stubs.h"
#include "vault.h"
#include "vpn.h"

/* ---- Settings and the vault, in memory ------------------------------------------ */
#define SLOTS 8
static struct {
    char key[16], value[200];
} s_set[SLOTS]; // all in "vpn"

static int slot(const char *ns, const char *key)
{
    if (strcmp(ns, "vpn")) __builtin_trap(); // vpn.c keeps to its own group
    for (int i = 0; i < SLOTS; i++)
        if (s_set[i].key[0] && !strcmp(s_set[i].key, key)) return i;
    return -1;
}
bool setting_get(const char *ns, const char *key, char *out, size_t cap)
{
    const int i = slot(ns, key);
    out[0] = '\0';
    if (i < 0 || strlen(s_set[i].value) >= cap) return false; // too long: not read at all, as NVS
    strcpy(out, s_set[i].value);
    return true;
}
bool setting_set(const char *ns, const char *key, const char *value)
{
    int i = slot(ns, key);
    if (!value) {
        if (i >= 0) memset(&s_set[i], 0, sizeof(s_set[i]));
        return true;
    }
    for (int j = 0; i < 0 && j < SLOTS; j++)
        if (!s_set[j].key[0]) i = j;
    if (i < 0 || strlen(key) > 15 || strlen(value) >= sizeof(s_set[i].value)) return false;
    snprintf(s_set[i].key, sizeof(s_set[i].key), "%s", key);
    snprintf(s_set[i].value, sizeof(s_set[i].value), "%s", value);
    return true;
}
static char s_stored_key[200];
static bool s_locked;
secret_t secret_get(const char *ns, const char *key, char *out, size_t cap)
{
    out[0] = '\0';
    if (s_locked) return SECRET_LOCKED;
    if (!s_stored_key[0]) return SECRET_NONE;
    if (strlen(s_stored_key) >= cap) return SECRET_BAD;
    strcpy(out, s_stored_key);
    return SECRET_OK;
}
bool secret_set(const char *ns, const char *key, const char *value)
{
    if (s_locked || !value) return false;
    snprintf(s_stored_key, sizeof(s_stored_key), "%s", value);
    return true;
}
void esp_fill_random(void *buf, size_t len)
{
    memset(buf, 0x5a, len);
}

/* ---- What vpn_task() calls; this target doesn't run it ---------------------------- */
net_info_t net_info(void)
{
    return (net_info_t){.state = NET_UP};
}
esp_err_t esp_netif_tcpip_exec(esp_netif_callback_fn fn, void *ctx)
{
    return fn(ctx);
}
esp_err_t esp_wireguard_init(wireguard_config_t *config, wireguard_ctx_t *ctx)
{
    return ESP_OK;
}
esp_err_t esp_wireguard_connect(wireguard_ctx_t *ctx)
{
    return ESP_OK;
}
esp_err_t esp_wireguard_add_allowed_ip(const wireguard_ctx_t *ctx, const char *ip, const char *mask)
{
    return ESP_OK;
}
esp_err_t esp_wireguard_peer_is_up(const wireguard_ctx_t *ctx)
{
    return ESP_OK;
}
esp_err_t esp_wireguard_disconnect(wireguard_ctx_t *ctx)
{
    return ESP_OK;
}

// Never the real DNS: one name only.
int getaddrinfo(const char *host, const char *service, const struct addrinfo *hints,
                struct addrinfo **res)
{
    if (strcmp(host, "hub.test")) return EAI_NONAME;
    struct addrinfo *a = calloc(1, sizeof(*a) + sizeof(struct sockaddr_in));
    struct sockaddr_in *sin = (struct sockaddr_in *)(a + 1);
    sin->sin_family = AF_INET;
    inet_pton(AF_INET, "192.0.2.1", &sin->sin_addr);
    a->ai_family = AF_INET;
    a->ai_addr = (struct sockaddr *)sin;
    a->ai_addrlen = sizeof(*sin);
    *res = a;
    return 0;
}
void freeaddrinfo(struct addrinfo *res)
{
    free(res);
}

// Included, so that load() and its results can be looked at.
#include "../../main/vpn.c"

/* ---- The checks ----------------------------------------------------------------- */
static const char *setting(const char *key)
{
    const int i = slot("vpn", key);
    return i < 0 ? NULL : s_set[i].value;
}

// Is address in network/mask, each read as the tunnel reads them?
static bool inside(const char *address, const char *net, const char *mask)
{
    struct in_addr a, n, m;
    return inet_aton(address, &a) && inet_aton(net, &n) && inet_aton(mask, &m) &&
           (a.s_addr & m.s_addr) == (n.s_addr & m.s_addr);
}

// What load() handed to the WireGuard library.
static void check_loaded(void)
{
    const char *endpoint = setting("endpoint"), *colon = strrchr(endpoint, ':');
    if (!colon || strcmp(s_cfg.address, setting("addr")) ||
        strcmp(s_cfg.public_key, setting("peer")))
        __builtin_trap();
    if (strcmp(s_cfg.private_key, s_stored_key) || s_cfg.netmask != s_mask) __builtin_trap();
    // The host: what is before the last ':', at most as much as s_host holds (vpn_set() refuses longer ones).
    size_t host = colon - endpoint;
    if (host > sizeof(s_host) - 1) host = sizeof(s_host) - 1;
    if (strlen(s_cfg.endpoint) != host || memcmp(s_cfg.endpoint, endpoint, host)) __builtin_trap();
    if (!inside(s_addr, s_net, s_mask))
        __builtin_trap(); // the only route into the tunnel holds our own address
    // The mask is a run of ones, as many as the network says.
    struct in_addr m;
    if (!inet_aton(s_mask, &m)) __builtin_trap();
    const uint32_t mask = ntohl(m.s_addr);
    if (!mask || (~mask & (~mask + 1))) __builtin_trap();
}

int LLVMFuzzerInitialize(int *argc, char ***argv)
{
    return sodium_init() < 0 ? 2 : 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1) return 0;
    const uint8_t flags = data[0];
    // Six texts, each in a block of its own, so that reading past one is noticed.
    char *t[6];
    const uint8_t *p = data + 1, *end = data + size;
    for (int i = 0; i < 6; i++) {
        const uint8_t *nul = memchr(p, 0, end - p);
        const size_t n = nul ? (size_t)(nul - p) : (size_t)(end - p);
        t[i] = malloc(n + 1);
        memcpy(t[i], p, n);
        t[i][n] = '\0';
        p = nul ? nul + 1 : end;
    }
    memset(s_set, 0, sizeof(s_set));
    memset(&s_cfg, 0, sizeof(s_cfg));
    s_locked = flags & 4;
    snprintf(s_stored_key, sizeof(s_stored_key), "%s", flags & 2 ? t[4] : "");

    if (flags & 1) {
        const char *keys[] = {"addr", "peer", "endpoint", "net"};
        for (int i = 0; i < 4; i++)
            setting_set("vpn", keys[i], t[i]);
        if (load() == VPN_WAITING) check_loaded();
    } else {
        char before[sizeof(s_set)], key_before[sizeof(s_stored_key)];
        memcpy(before, s_set, sizeof(s_set));
        memcpy(key_before, s_stored_key, sizeof(s_stored_key));
        if (vpn_set(t[0], t[1], t[2], t[3])) {
            // Accepted: saved exactly, and it starts a tunnel with those values.
            if (strcmp(setting("addr"), t[0]) || strcmp(setting("peer"), t[1]) ||
                strcmp(setting("endpoint"), t[2]) || strcmp(setting("net"), t[3]))
                __builtin_trap();
            if (s_locked || !s_stored_key[0] || (key_before[0] && strcmp(s_stored_key, key_before)))
                __builtin_trap(); // a key there is never replaced
            if (load() != VPN_WAITING) __builtin_trap();
            check_loaded();
            // The port: all digits, 1 to 65535, and that is the port used.
            const char *colon = strrchr(t[2], ':');
            const size_t digits = strspn(colon + 1, "0123456789");
            if (!digits || colon[1 + digits] || s_cfg.port < 1 ||
                strtoul(colon + 1, NULL, 10) != s_cfg.port)
                __builtin_trap();
            if (strlen(s_cfg.endpoint) != (size_t)(colon - t[2]))
                __builtin_trap(); // the host isn't cut short
            unsigned char raw[32];
            size_t n = 0;
            if (sodium_base642bin(raw, sizeof(raw), s_cfg.public_key, strlen(s_cfg.public_key),
                                  NULL, &n, NULL, sodium_base64_VARIANT_ORIGINAL) ||
                n != 32)
                __builtin_trap();
        } else if (memcmp(before, s_set, sizeof(s_set))) {
            __builtin_trap(); // refused, but something was saved
        }
    }

    // vpn_covers(): through the tunnel exactly when the address is in the saved network.
    char net[16], mask[16];
    const char *saved = setting("net");
    struct in_addr a;
    const char *ip = inet_aton(t[5], &a) ? t[5] : !strcmp(t[5], "hub.test") ? "192.0.2.1" : NULL;
    const bool want = saved && strlen(saved) < NETWORK_MAX && parse_net(saved, net, mask) && ip &&
                      inside(ip, net, mask);
    if (vpn_covers(t[5]) != want) __builtin_trap();

    for (int i = 0; i < 6; i++)
        free(t[i]);
    return 0;
}
