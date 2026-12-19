/*
 * PC test of main/vpn.c, the WireGuard tunnel; run by test/update.sh, which
 * has libsodium ready (the keys are real X25519 keys in base64).
 *
 * vpn.c is built unchanged, as on the Tab5: the headers in test/stubs stand in
 * for ESP-IDF, lwIP, FreeRTOS and the WireGuard library, and this file fakes
 * the calls behind them: the library (it remembers what it was given, and
 * whether a tunnel is left behind), the TCP/IP task, DNS, the vault, the
 * settings, the Wi-Fi's state and the clock. The real libsodium is linked.
 *
 * vpn.c's task runs here as a function, as in test/net_unit.c: each pause of a
 * second is one round, meanwhile() can act as other tasks would, and after the
 * rounds a test asked for, a jump (longjmp) ends the task.
 *
 * What matters most: vpn_set() refuses anything not valid and then saves
 * nothing, and what it accepts can be used; our private key is made once, never
 * replaced while it can't be read, and never shown or logged; the preshared
 * key, if there is one, reaches the library, and a damaged one stops the
 * tunnel instead of being left out; the tunnel is only started with
 * everything in place, and always taken down before it is started again.
 *
 * Each test runs in a process of its own (fork): vpn.c keeps its state in
 * static variables.
 */
#define _GNU_SOURCE
#include <netdb.h>
#include <setjmp.h>
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_wireguard.h"
#include "lwip/sockets.h"
#include "stubs.h"
#include "vault.h"
#include "vpn.h"

#define SEC 1000000LL
#define NOW 1797000000 // December 2026: the clock is set
// The hub's public key: bytes 0 to 31, in base64 as `wg pubkey` prints a key.
#define PEER "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8="
// A preshared key: bytes 32 to 63, as `wg genpsk` would print them.
#define PSK "ICEiIyQlJicoKSorLC0uLzAxMjM0NTY3ODk6Ozw9Pj8="

/* ---- Checks ------------------------------------------------------------------ */
static const char *s_test;
static int s_failed;
static void check(const char *what, bool ok, int line)
{
    if (ok) return;
    printf("     %s, line %d: %s\n", s_test, line, what);
    s_failed++;
}
#define CHECK(c) check(#c, (c), __LINE__)

static char s_log[1 << 15];
static size_t s_log_len;
static void on_log(const char *tag, const char *line)
{
    const int n = snprintf(s_log + s_log_len, sizeof(s_log) - s_log_len, "%s: %s\n", tag, line);
    if (n > 0 && (size_t)n < sizeof(s_log) - s_log_len) s_log_len += (size_t)n;
}

/* ---- Settings (board.c) ------------------------------------------------------- */
typedef struct {
    char ns[16], key[16], value[128];
} setting_t;
static setting_t s_settings[32];
static int s_nsettings, s_setting_writes, s_settings_fail_after = -1;

static setting_t *find_setting(const char *ns, const char *key)
{
    for (int i = 0; i < s_nsettings; i++)
        if (!strcmp(s_settings[i].ns, ns) && !strcmp(s_settings[i].key, key)) return &s_settings[i];
    return NULL;
}
// As NVS: a value that doesn't fit is not read at all.
bool setting_get(const char *ns, const char *key, char *out, size_t cap)
{
    const setting_t *s = find_setting(ns, key);
    out[0] = '\0';
    if (!s || strlen(s->value) >= cap) return false;
    strcpy(out, s->value);
    return true;
}
bool setting_set(const char *ns, const char *key, const char *value)
{
    if (s_settings_fail_after == 0) return false; // the flash is full
    if (s_settings_fail_after > 0) s_settings_fail_after--;
    setting_t *s = find_setting(ns, key);
    s_setting_writes++;
    if (!value) {
        if (s) *s = s_settings[--s_nsettings];
        return true;
    }
    if (!s) {
        if (s_nsettings == 32) abort();
        s = &s_settings[s_nsettings++];
        snprintf(s->ns, sizeof(s->ns), "%s", ns);
        snprintf(s->key, sizeof(s->key), "%s", key);
    }
    snprintf(s->value, sizeof(s->value), "%s", value);
    return true;
}
static const char *setting(const char *key) // in "vpn"; NULL: not set
{
    const setting_t *s = find_setting("vpn", key);
    return s ? s->value : NULL;
}

/* ---- The vault: our private key and the preshared key ---------------------------- */
static char s_priv[128], s_psk[128]; // as stored, base64; "": none
static secret_t s_vault = SECRET_OK; // LOCKED or BAD: what secret_get() says instead
static int s_secret_sets;
static bool s_secret_set_fails; // the flash is full

static char *secret(const char *ns, const char *key) // vpn.c has these two only
{
    CHECK(!strcmp(ns, "vpn") && (!strcmp(key, "priv") || !strcmp(key, "psk")));
    return !strcmp(key, "psk") ? s_psk : s_priv;
}
secret_t secret_get(const char *ns, const char *key, char *out, size_t cap)
{
    const char *stored = secret(ns, key);
    out[0] = '\0';
    if (s_vault != SECRET_OK) return s_vault;
    if (!stored[0]) return SECRET_NONE;
    if (strlen(stored) >= cap) return SECRET_BAD;
    strcpy(out, stored);
    return SECRET_OK;
}
// NULL erases, as vault.c does; the private key is never erased by vpn.c.
bool secret_set(const char *ns, const char *key, const char *value)
{
    char *stored = secret(ns, key);
    CHECK(value || stored == s_psk);
    s_secret_sets++;
    if (s_vault != SECRET_OK || s_secret_set_fails) return false;
    snprintf(stored, 128, "%s", value ? value : "");
    return true;
}
void esp_fill_random(void *buf, size_t len)
{
    memset(buf, 0xff, len); // every bit set: shows what the key's shaping clears
}

/* ---- Wi-Fi, the clock, DNS ----------------------------------------------------- */
static net_state_t s_wifi = NET_UP;
net_info_t net_info(void)
{
    return (net_info_t){.state = s_wifi};
}
static time_t s_clock = NOW;
time_t time(time_t *out)
{
    if (out) *out = s_clock;
    return s_clock;
}

// Names: hub.example is in the tunnel's network, far.example is not, and
// slow.example is not found.
static int s_lookups, s_open_answers;
int getaddrinfo(const char *host, const char *service, const struct addrinfo *hints,
                struct addrinfo **res)
{
    s_lookups++;
    CHECK(!service && hints && hints->ai_family == AF_INET);
    const char *ip = !strcmp(host, "hub.example")   ? "192.0.2.1"
                     : !strcmp(host, "far.example") ? "198.51.100.7"
                                                    : NULL;
    if (!ip) return EAI_NONAME;
    struct addrinfo *a = calloc(1, sizeof(*a) + sizeof(struct sockaddr_in));
    struct sockaddr_in *sin = (struct sockaddr_in *)(a + 1);
    sin->sin_family = AF_INET;
    inet_pton(AF_INET, ip, &sin->sin_addr);
    a->ai_family = AF_INET;
    a->ai_addr = (struct sockaddr *)sin;
    a->ai_addrlen = sizeof(*sin);
    *res = a;
    s_open_answers++;
    return 0;
}
void freeaddrinfo(struct addrinfo *res)
{
    s_open_answers--;
    free(res);
}

/* ---- The WireGuard library, in the TCP/IP task --------------------------------- */
static bool s_in_tcpip;
esp_err_t esp_netif_tcpip_exec(esp_netif_callback_fn fn, void *ctx)
{
    CHECK(!s_in_tcpip);
    s_in_tcpip = true;
    const esp_err_t r = fn(ctx);
    s_in_tcpip = false;
    return r;
}

static struct {
    char priv[64], psk[64], peer[64], addr[32], mask[32], host[80];
    uint16_t port, keepalive;
} s_given; // what the last init was given
// Where the last init found the keys: vpn.c's own copies, 45 bytes each
// (KEY_B64), so a test can see whether they are wiped later.
static const char *s_priv_at, *s_psk_at;
static esp_err_t s_init_err, s_allowed_err, s_peer_up = ESP_FAIL;
static esp_err_t s_connect_answers[32]; // what connect returns, in turn; then ESP_OK
static int s_nanswers, s_answered;
static int s_inits, s_connects, s_allowed, s_disconnects, s_checks;
static int s_tunnels; // made and not yet taken down: never more than one
static char s_allowed_ip[32], s_allowed_mask[32];
static char s_netif; // stands for the tunnel's network interface

static void copy(char *to, size_t cap, const char *from)
{
    snprintf(to, cap, "%s", from ? from : "(null)");
}
esp_err_t esp_wireguard_init(wireguard_config_t *config, wireguard_ctx_t *ctx)
{
    CHECK(s_in_tcpip && !ctx->netif);
    CHECK(s_tunnels == 0); // the last one was taken down first
    s_inits++;
    if (s_init_err) return s_init_err;
    s_priv_at = config->private_key;
    if (config->preshared_key) s_psk_at = config->preshared_key;
    copy(s_given.priv, sizeof(s_given.priv), config->private_key);
    copy(s_given.peer, sizeof(s_given.peer), config->public_key);
    copy(s_given.psk, sizeof(s_given.psk), config->preshared_key);
    copy(s_given.addr, sizeof(s_given.addr), config->address);
    copy(s_given.mask, sizeof(s_given.mask), config->netmask);
    copy(s_given.host, sizeof(s_given.host), config->endpoint);
    s_given.port = config->port;
    s_given.keepalive = config->persistent_keepalive;
    ctx->config = config;
    return ESP_OK;
}
// As the library: the interface is made at the first try, then the name is
// looked up (ESP_ERR_RETRY while that goes on).
esp_err_t esp_wireguard_connect(wireguard_ctx_t *ctx)
{
    CHECK(s_in_tcpip && ctx->config);
    s_connects++;
    if (!ctx->netif) {
        ctx->netif = (struct netif *)&s_netif;
        s_tunnels++;
    }
    return s_answered < s_nanswers ? s_connect_answers[s_answered++] : ESP_OK;
}
esp_err_t esp_wireguard_add_allowed_ip(const wireguard_ctx_t *ctx, const char *ip, const char *mask)
{
    CHECK(s_in_tcpip && ctx->netif);
    s_allowed++;
    copy(s_allowed_ip, sizeof(s_allowed_ip), ip);
    copy(s_allowed_mask, sizeof(s_allowed_mask), mask);
    return s_allowed_err;
}
esp_err_t esp_wireguard_peer_is_up(const wireguard_ctx_t *ctx)
{
    CHECK(s_in_tcpip && ctx->netif);
    s_checks++;
    return s_peer_up;
}
esp_err_t esp_wireguard_disconnect(wireguard_ctx_t *ctx)
{
    CHECK(s_in_tcpip);
    CHECK(ctx->netif); // the library would use the missing interface
    s_disconnects++;
    if (ctx->netif) s_tunnels--;
    ctx->netif = NULL;
    return ESP_OK;
}

/* ---- Running the task ----------------------------------------------------------- */
static jmp_buf s_task_jump;
static int s_round, s_rounds;
static void (*s_meanwhile)(int round);
static vpn_state_t s_state_at[400]; // vpn_state() after each round
static int s_inits_at[400], s_disconnects_at[400];

// The task's loop pauses for a second: one round.
static void on_delay(TickType_t ticks)
{
    if (ticks != 1000) return;
    s_round++;
    if (s_meanwhile) s_meanwhile(s_round);
    if (s_round < 400) {
        s_state_at[s_round] = vpn_state();
        s_inits_at[s_round] = s_inits;
        s_disconnects_at[s_round] = s_disconnects;
    }
    if (s_round >= s_rounds) longjmp(s_task_jump, 1);
}
// Runs vpn.c's task from its start. It must not be run again while a tunnel
// it made is still there: that one would be forgotten, as by a restart.
static void run_task(int rounds)
{
    s_round = 0;
    s_rounds = rounds;
    if (setjmp(s_task_jump) == 0) stub_task_fn(NULL);
}

// A key of our own, and settings as `vpn set` saves them.
static void configured(void)
{
    unsigned char priv[32];
    for (int i = 0; i < 32; i++)
        priv[i] = (unsigned char)(i * 7 + 1);
    sodium_bin2base64(s_priv, sizeof(s_priv), priv, 32, sodium_base64_VARIANT_ORIGINAL);
    setting_set("vpn", "addr", "192.0.2.5");
    setting_set("vpn", "peer", PEER);
    setting_set("vpn", "endpoint", "hub.example:51820");
    setting_set("vpn", "net", "192.0.2.0/24");
    s_setting_writes = 0;
}
static bool nothing_saved(void)
{
    return s_setting_writes == 0 && s_secret_sets == 0 && !setting("addr") && !setting("peer") &&
           !setting("endpoint") && !setting("net");
}

/* ---- Our key -------------------------------------------------------------------- */
static void t_key_made_once(void)
{
    char pub[64], again[64];
    CHECK(vpn_public_key(pub, sizeof(pub)) && s_secret_sets == 1);
    unsigned char priv[33], expect[32], got[32];
    size_t n = 0;
    CHECK(sodium_base642bin(priv, sizeof(priv), s_priv, strlen(s_priv), NULL, &n, NULL,
                            sodium_base64_VARIANT_ORIGINAL) == 0 &&
          n == 32);
    CHECK(priv[0] == 0xf8 && priv[31] == 0x7f); // shaped as every X25519 key is
    CHECK(crypto_scalarmult_curve25519_base(expect, priv) == 0);
    CHECK(sodium_base642bin(got, sizeof(got), pub, strlen(pub), NULL, &n, NULL,
                            sodium_base64_VARIANT_ORIGINAL) == 0 &&
          n == 32);
    CHECK(!memcmp(got, expect, 32) && strcmp(pub, s_priv));
    // the next time, the same: it is never made again
    CHECK(vpn_public_key(again, sizeof(again)) && !strcmp(again, pub) && s_secret_sets == 1);
    CHECK(!strstr(s_log, s_priv));
}

// A key that can't be read now is never replaced by a new one.
static void t_key_not_replaced(void)
{
    char pub[64];
    configured();
    char stored[64];
    strcpy(stored, s_priv);
    s_vault = SECRET_LOCKED;
    CHECK(!vpn_public_key(pub, sizeof(pub)));
    s_vault = SECRET_BAD;
    CHECK(!vpn_public_key(pub, sizeof(pub)));
    s_vault = SECRET_OK;
    strcpy(s_priv, "not base64 at all!");
    CHECK(!vpn_public_key(pub, sizeof(pub)));
    strcpy(s_priv, "AAAA"); // base64, but 3 bytes
    CHECK(!vpn_public_key(pub, sizeof(pub)));
    strcpy(s_priv, "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"); // 33 bytes
    CHECK(!vpn_public_key(pub, sizeof(pub)));
    CHECK(s_secret_sets == 0);
}

// No key yet and the vault locked: no key, and none half made.
static void t_key_cant_be_saved(void)
{
    char pub[64] = "";
    s_vault = SECRET_LOCKED;
    CHECK(!vpn_public_key(pub, sizeof(pub)) && !pub[0]);
    s_vault = SECRET_OK;
    s_secret_set_fails = true; // the vault is open, but the flash is full
    CHECK(!vpn_public_key(pub, sizeof(pub)) && !pub[0] && !s_priv[0]);
    s_secret_set_fails = false;
    CHECK(vpn_public_key(pub, sizeof(pub)) && s_priv[0]);
}

/* ---- vpn_set(): everything checked first ----------------------------------------- */
// vpn_valid() must say no too: the shell then says "That isn't right" instead
// of "Could not save that".
static void refused(const char *address, const char *peer, const char *endpoint,
                    const char *network, int line)
{
    s_setting_writes = s_secret_sets = 0;
    if (vpn_valid(address, peer, endpoint, network) || vpn_set(address, peer, endpoint, network) ||
        !nothing_saved()) {
        printf("     %s, line %d: vpn_set(\"%s\", \"%s\", \"%s\", \"%s\") was taken\n", s_test,
               line, address, peer, endpoint, network);
        s_failed++;
    }
}
#define REFUSED(a, p, e, n) refused(a, p, e, n, __LINE__)
#define GOOD_ADDR           "192.0.2.5"
#define GOOD_EP             "hub.example:51820"
#define GOOD_NET            "192.0.2.0/24"

static void t_set_refuses_addresses(void)
{
    const char *bad[] = {"",
                         "192.0.2",
                         "192.0.2.256",
                         "192.0.2.5.1",
                         "192.0.2.5x",
                         "192.0.2.5 ",
                         "-1.0.2.5",
                         "a.b.c.d",
                         "192.0.2.-5",
                         " 192.0.2.5",
                         "192.0.2.5/24",
                         "4294967488.0.2.5",
                         "198.51.100.5"}; // the last: not in the tunnel's network
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++)
        REFUSED(bad[i], PEER, GOOD_EP, GOOD_NET);
}

static void t_set_refuses_keys(void)
{
    const char *bad[] = {
        "",
        "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8",   // 43: the = is missing
        "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8==", // 45
        "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh9=",  // 44, bits left over: not how base64 ends
        "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaG-wdHh8=",  // URL-safe base64, not WireGuard's
        "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaG wdHh8=",  // a space
        "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=\n",
        "\x1b[2JAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=", // would clear the screen
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++)
        REFUSED(GOOD_ADDR, bad[i], GOOD_EP, GOOD_NET);
    // 44 characters of good base64, but 31 bytes
    unsigned char raw[31] = {1};
    char short_key[64];
    sodium_bin2base64(short_key, sizeof(short_key), raw, sizeof(raw),
                      sodium_base64_VARIANT_ORIGINAL);
    CHECK(strlen(short_key) == 44);
    REFUSED(GOOD_ADDR, short_key, GOOD_EP, GOOD_NET);
}

static void t_set_refuses_endpoints(void)
{
    char long_host[80];
    memset(long_host, 'h', 64);
    strcpy(long_host + 64, ":51820"); // a name of 64: one more than there is room for
    // The last four: more than digits after the ':' (found by test/libfuzzer/vpn.c)
    const char *bad[] = {"hub.example",
                         "hub.example:",
                         "hub.example:0",
                         "hub.example:65536",
                         "hub.example:-1",
                         "hub.example:abc",
                         long_host,
                         "hub.example:51820x",
                         "hub.example: 51820",
                         "hub.example:+51820",
                         "hub.example:4294967297"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++)
        REFUSED(GOOD_ADDR, PEER, bad[i], GOOD_NET);
}

static void t_set_refuses_networks(void)
{
    const char *bad[] = {"",
                         "192.0.2.0",
                         "192.0.2.0/0",
                         "192.0.2.0/33",
                         "192.0.2.0/24x",
                         "300.0.2.0/24",
                         "192.0.2/24",
                         "192.0.2.0/-8",
                         "198.51.100.0/24"}; // the last: our address isn't in it
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++)
        REFUSED(GOOD_ADDR, PEER, GOOD_EP, bad[i]);
}

static void t_set_saves(void)
{
    vpn_start();
    char pub[64];
    CHECK(strlen(PEER) == 44);
    CHECK(vpn_valid(GOOD_ADDR, PEER, GOOD_EP, GOOD_NET) && nothing_saved()); // it only looks
    CHECK(vpn_set(GOOD_ADDR, PEER, GOOD_EP, GOOD_NET));
    CHECK(!strcmp(setting("addr"), GOOD_ADDR) && !strcmp(setting("peer"), PEER));
    CHECK(!strcmp(setting("endpoint"), GOOD_EP) && !strcmp(setting("net"), GOOD_NET));
    CHECK(s_secret_sets == 1 && vpn_public_key(pub, sizeof(pub))); // our key was made with it
    // the smallest and largest networks, and an address that is its own network
    CHECK(vpn_set("192.0.2.5", PEER, "192.0.2.1:1", "192.0.2.5/32"));
    CHECK(vpn_set("10.1.2.3", PEER, "hub.example:65535", "10.0.0.0/1"));
    CHECK(s_secret_sets == 1);
    // the flash fills up half way: false, as vpn.h says
    s_settings_fail_after = 2;
    CHECK(!vpn_set(GOOD_ADDR, PEER, GOOD_EP, GOOD_NET) &&
          vpn_valid(GOOD_ADDR, PEER, GOOD_EP, GOOD_NET));
}

// The flash fills up at any of the four settings: false, as vpn.h says. Each
// time all four are written again, so the next try that works leaves them whole.
static void t_set_flash_full(void)
{
    char pub[64];
    CHECK(vpn_public_key(pub, sizeof(pub))); // the key is not what this is about
    for (int k = 0; k < 4; k++) {
        s_settings_fail_after = k;
        CHECK(!vpn_set(GOOD_ADDR, PEER, GOOD_EP, GOOD_NET));
    }
    s_settings_fail_after = 4;
    CHECK(vpn_set(GOOD_ADDR, PEER, GOOD_EP, GOOD_NET));
    CHECK(!strcmp(setting("addr"), GOOD_ADDR) && !strcmp(setting("peer"), PEER));
    CHECK(!strcmp(setting("endpoint"), GOOD_EP) && !strcmp(setting("net"), GOOD_NET));
}

// The vault is locked and there is no key yet: nothing is saved.
static void t_set_needs_a_key(void)
{
    s_vault = SECRET_LOCKED;
    CHECK(!vpn_set(GOOD_ADDR, PEER, GOOD_EP, GOOD_NET) && nothing_saved());
}

// What vpn_set() takes, the task must be able to read back and use.
static void t_set_takes_only_what_works(void)
{
    char ep[100], longest[100];
    memset(ep, 'h', 50);
    strcpy(ep + 50, ".example:00000000000000000000051820"); // 85 characters, a name of 58
    memset(longest, 'h', 63);
    strcpy(longest + 63, ":000000000051820"); // 79 characters, a name of 63: just fits
    const char *cases[][3] = {
        {GOOD_ADDR, ep, GOOD_NET},
        {GOOD_ADDR, GOOD_EP, "000192.000000000.2.0/024"},
        {"192.000.002.0005", GOOD_EP, GOOD_NET},
        {"192.000.002.005", longest, "192.000.002.000/0000024"}, // each as long as can be read
    };
    vpn_start();
    int taken = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        s_inits = s_tunnels = 0; // the task starts from nothing each time
        if (!vpn_set(cases[i][0], PEER, cases[i][1], cases[i][2])) continue; // refused: fine
        taken++;
        run_task(1);
        if (s_inits != 1 || vpn_state() == VPN_NONE) {
            printf("     %s: vpn_set(\"%s\", PEER, \"%s\", \"%s\") was taken, but can't be used\n",
                   s_test, cases[i][0], cases[i][1], cases[i][2]);
            s_failed++;
        }
    }
    CHECK(taken == 1 && s_given.port == 51820 && !strcmp(s_given.addr, "192.000.002.005"));
}

/* ---- The tunnel ------------------------------------------------------------------ */
static void t_task_start(void)
{
    vpn_start();
    CHECK(stub_task_fn && !strcmp(stub_task_name, "vpn") && stub_task_stack == 6144);
    CHECK(vpn_state() == VPN_NONE);
}

static void t_task_cant_start(void)
{
    stub_task_create_fails = true;
    vpn_start();
    CHECK(vpn_state() == VPN_FAILED);
}

static void t_not_set_up(void)
{
    vpn_start();
    run_task(3);
    CHECK(vpn_state() == VPN_NONE && s_inits == 0);
}

// Half a configuration (a power cut during `vpn set`, or flash trouble) or a
// damaged one: no tunnel is tried, and nothing in it is used.
static void t_half_configured(void)
{
    static const char *const KEYS[] = {"addr", "peer", "endpoint", "net"};
    static const char *const DAMAGED[][2] = {
        {"endpoint", "hub.example"}, // no port
        {"net", "192.0.2.0/33"},     // no such network
        {"addr", "198.51.100.5"},    // not in the tunnel's network
        {"addr", "192.0.2.5x"},      // no address
    };
    vpn_start();
    for (size_t i = 0; i < 4 + sizeof(DAMAGED) / sizeof(*DAMAGED); i++) {
        configured();
        if (i < 4)
            setting_set("vpn", KEYS[i], NULL);
        else
            setting_set("vpn", DAMAGED[i - 4][0], DAMAGED[i - 4][1]);
        run_task(2);
        if (s_inits || s_lookups || vpn_state() != VPN_NONE) {
            printf("     %s: case %zu: a tunnel was tried\n", s_test, i);
            s_failed++;
        }
    }
}

static void t_connects(void)
{
    configured();
    s_peer_up = ESP_OK;
    vpn_start();
    run_task(2);
    CHECK(s_inits == 1 && s_connects == 1 && s_allowed == 1 && s_tunnels == 1);
    CHECK(!strcmp(s_given.priv, s_priv) && !strcmp(s_given.peer, PEER) &&
          !strcmp(s_given.addr, "192.0.2.5"));
    CHECK(!strcmp(s_given.mask, "255.255.255.0") && !strcmp(s_given.host, "hub.example"));
    CHECK(s_given.port == 51820 && s_given.keepalive == 25);
    CHECK(!strcmp(s_allowed_ip, "192.0.2.0") && !strcmp(s_allowed_mask, "255.255.255.0"));
    CHECK(vpn_state() == VPN_UP && s_state_at[2] == VPN_UP);
    CHECK(strstr(s_log, "Tunnel to hub.example is up") && !strstr(s_log, s_priv));
    CHECK(vpn_wait_up(1000));
}

// Each thing that must be there first.
static void t_waits_for_everything(void)
{
    configured();
    vpn_start();
    s_vault = SECRET_LOCKED;
    run_task(2);
    CHECK(vpn_state() == VPN_LOCKED && s_inits == 0);
    s_vault = SECRET_OK;
    s_wifi = NET_JOINING;
    run_task(2);
    CHECK(vpn_state() == VPN_WAITING && s_inits == 0);
    s_wifi = NET_UP;
    s_clock = 1700000000; // the clock was never set: handshakes would be refused
    run_task(2);
    CHECK(vpn_state() == VPN_WAITING && s_inits == 0);
    s_clock = NOW;
    s_priv[0] = '\0'; // no key of our own
    run_task(2);
    CHECK(vpn_state() == VPN_NONE && s_inits == 0);
    // a damaged setting: not used
    configured();
    setting_set("vpn", "net", "192.0.2.0");
    run_task(2);
    CHECK(vpn_state() == VPN_NONE && s_inits == 0);
    setting_set("vpn", "net", "198.51.100.0/24");
    run_task(2);
    CHECK(vpn_state() == VPN_NONE && s_inits == 0);
    setting_set("vpn", "net", GOOD_NET);
    setting_set("vpn", "endpoint", "hub.example");
    run_task(2);
    CHECK(vpn_state() == VPN_NONE && s_inits == 0);
    setting_set("vpn", "endpoint", GOOD_EP);
    run_task(2);
    CHECK(s_inits == 1 && vpn_state() == VPN_WAITING); // no answer from the hub yet
}

// The hub's name takes a while to look up.
static void t_name_lookup_waits(void)
{
    configured();
    s_peer_up = ESP_OK;
    for (int i = 0; i < 5; i++)
        s_connect_answers[s_nanswers++] = ESP_ERR_RETRY;
    vpn_start();
    run_task(2);
    CHECK(s_inits == 1 && s_connects == 6 && s_allowed == 1 && vpn_state() == VPN_UP);
}

// Never found: after 5 s it starts all over, the half-made tunnel taken down first.
static void t_name_never_found(void)
{
    configured();
    for (int i = 0; i < 25; i++)
        s_connect_answers[s_nanswers++] = ESP_ERR_RETRY;
    vpn_start();
    run_task(2);
    CHECK(s_inits_at[1] == 1 && s_disconnects_at[1] == 0);
    CHECK(strstr(s_log, "Could not start") != NULL);
    // the second start finds it after five more tries
    CHECK(s_inits == 2 && s_connects == 26 && s_disconnects == 1 && s_allowed == 1 &&
          s_tunnels == 1);
}

static void t_init_fails(void)
{
    configured();
    s_init_err = ESP_ERR_NO_MEM;
    vpn_start();
    run_task(3);
    CHECK(s_inits == 3 && s_connects == 0 && s_disconnects == 0 && s_tunnels == 0);
    CHECK(vpn_state() == VPN_WAITING);
}

static void t_route_fails(void)
{
    configured();
    s_allowed_err = ESP_FAIL;
    vpn_start();
    run_task(2);
    CHECK(s_inits == 2 && s_allowed == 2 && s_disconnects == 1 && s_tunnels == 1);
}

static void wifi_comes_and_goes(int round)
{
    if (round == 3) s_wifi = NET_IDLE;
    if (round == 6) s_wifi = NET_UP;
}
// The tunnel goes down with the Wi-Fi, and comes back with it.
static void t_follows_wifi(void)
{
    configured();
    s_peer_up = ESP_OK;
    s_meanwhile = wifi_comes_and_goes;
    vpn_start();
    run_task(8);
    CHECK(s_state_at[2] == VPN_UP && s_state_at[4] == VPN_WAITING && s_state_at[8] == VPN_UP);
    CHECK(s_inits == 2 && s_disconnects == 1 && s_tunnels == 1);
}

static void new_settings(int round)
{
    if (round == 3) CHECK(vpn_set("192.0.2.77", PEER, "192.0.2.1:51821", GOOD_NET));
}
// New settings: the tunnel is started again with them.
static void t_restart_with_new_settings(void)
{
    configured();
    s_peer_up = ESP_OK;
    s_meanwhile = new_settings;
    vpn_start();
    run_task(5);
    CHECK(s_inits == 2 && s_disconnects == 1 && s_tunnels == 1);
    CHECK(!strcmp(s_given.addr, "192.0.2.77") && !strcmp(s_given.host, "192.0.2.1") &&
          s_given.port == 51821);
}

static void hub_answers_late(int round)
{
    if (round == 200) s_peer_up = ESP_OK;
    if (round == 210) s_peer_up = ESP_FAIL;
}
// Two minutes without an answer: looked up and started again. An answer
// before that starts the count again.
static void t_hub_silent(void)
{
    configured();
    s_meanwhile = hub_answers_late;
    vpn_start();
    run_task(340);
    CHECK(s_inits_at[120] == 1 && s_disconnects_at[120] == 0 && s_state_at[120] == VPN_WAITING);
    CHECK(s_inits_at[122] == 2 && s_disconnects_at[122] == 1);
    CHECK(s_state_at[201] == VPN_UP && s_state_at[212] == VPN_WAITING);
    CHECK(strstr(s_log, "Tunnel to hub.example is up") &&
          strstr(s_log, "Tunnel to hub.example is down"));
    // silent again from 210: two minutes from then, not from the start
    CHECK(s_inits_at[329] == 2 && s_inits == 3 && s_tunnels == 1);
}

static void t_wait_up(void)
{
    configured();
    vpn_start();
    const int64_t before = stub_now_us;
    CHECK(!vpn_wait_up(1000) && stub_now_us - before == 1000 * 1000);
    CHECK(!vpn_wait_up(0));
}

/* ---- vpn_covers(): is a host reached through the tunnel? ------------------------- */
static void t_covers(void)
{
    CHECK(!vpn_covers("192.0.2.9")); // no tunnel set up
    configured();
    CHECK(vpn_covers("192.0.2.9") && vpn_covers("192.0.2.255") && !vpn_covers("192.0.3.1"));
    CHECK(!vpn_covers("198.51.100.7") && s_lookups == 0);
    CHECK(vpn_covers("hub.example") && !vpn_covers("far.example") && !vpn_covers("slow.example"));
    CHECK(s_lookups == 3 && s_open_answers == 0);
    setting_set("vpn", "net", "192.0.2.0/33"); // damaged
    CHECK(!vpn_covers("192.0.2.9"));
}

/* ---- The preshared key ------------------------------------------------------------ */
static void psk_refused(const char *psk, int line)
{
    s_setting_writes = s_secret_sets = 0;
    if (vpn_set_psk(psk) || s_secret_sets != 0 || s_setting_writes != 0 || s_psk[0]) {
        printf("     %s, line %d: vpn_set_psk(\"%s\") was taken\n", s_test, line, psk);
        s_failed++;
    }
}
#define PSK_REFUSED(k) psk_refused(k, __LINE__)

// Only a key of 32 bytes in WireGuard's base64 is taken.
static void t_psk_refuses(void)
{
    const char *bad[] = {
        "",
        "off",
        "ICEiIyQlJicoKSorLC0uLzAxMjM0NTY3ODk6Ozw9Pj8",   // 43: the = is missing
        "ICEiIyQlJicoKSorLC0uLzAxMjM0NTY3ODk6Ozw9Pj8==", // 45
        "ICEiIyQlJicoKSorLC0uLzAxMjM0NTY3ODk6Ozw9Pj9=",  // bits left over
        "ICEiIyQlJicoKSorLC0uLzAxMjM0NTY3ODk6Ozw9Pj8=\n",
        "ICEiIyQlJicoKSorLC0uLzAxMjM0NTY3ODk6Ozw9P-8=", // URL-safe base64
        "ICEiIyQlJicoKSorLC0uLzAxMjM0NTY3ODk6Ozw9 j8=", // a space
        "not base64 at all, 44 characters of it!!!!!!",
        "\x1b[2JIyQlJicoKSorLC0uLzAxMjM0NTY3ODk6Ozw9Pj8=", // would clear the screen
        "AAAA",                                            // base64, 3 bytes
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++)
        PSK_REFUSED(bad[i]);
    unsigned char raw[33] = {1}; // 31 and 33 bytes in good base64
    char b64[64];
    sodium_bin2base64(b64, sizeof(b64), raw, 31, sodium_base64_VARIANT_ORIGINAL);
    PSK_REFUSED(b64);
    sodium_bin2base64(b64, sizeof(b64), raw, 33, sodium_base64_VARIANT_ORIGINAL);
    PSK_REFUSED(b64);
}

static char s_psk_given_at[10][64]; // what the library was given, by round
static void psk_on_and_off(int round)
{
    if (round < 10)
        snprintf(s_psk_given_at[round], sizeof(s_psk_given_at[round]), "%s", s_given.psk);
    if (round == 3) {
        CHECK(vpn_psk() == SECRET_NONE);
        CHECK(vpn_set_psk(PSK) && !strcmp(s_psk, PSK) && s_setting_writes == 0 && !setting("psk"));
        CHECK(vpn_psk() == SECRET_OK);
    }
    if (round == 6) CHECK(vpn_set_psk(NULL) && !s_psk[0] && vpn_psk() == SECRET_NONE);
}
// Saved as a secret (never as a plain setting), and the tunnel starts again
// with it; off, and again without it.
static void t_psk_set_and_off(void)
{
    configured();
    s_peer_up = ESP_OK;
    s_meanwhile = psk_on_and_off;
    vpn_start();
    run_task(9);
    CHECK(!strcmp(s_psk_given_at[2], "(null)")); // none: as it always was
    CHECK(!strcmp(s_psk_given_at[5], PSK) && s_inits_at[5] == 2 && s_disconnects_at[5] == 1);
    CHECK(!strcmp(s_psk_given_at[8], "(null)") && s_inits_at[8] == 3 && s_disconnects_at[8] == 2);
    CHECK(s_state_at[8] == VPN_UP && s_tunnels == 1 && !strstr(s_log, PSK));
}

// Locked, or the flash full: false, and nothing changes.
static void t_psk_not_saved(void)
{
    s_vault = SECRET_LOCKED;
    CHECK(!vpn_set_psk(PSK) && !s_psk[0] && vpn_psk() == SECRET_LOCKED);
    s_vault = SECRET_OK;
    s_secret_set_fails = true;
    CHECK(!vpn_set_psk(PSK) && !s_psk[0]);
}

// One that can't be read, or isn't a key: the tunnel doesn't start without it.
static void t_psk_damaged(void)
{
    configured();
    vpn_start();
    strcpy(s_psk, "AAAA");
    CHECK(vpn_psk() == SECRET_BAD);
    run_task(2);
    CHECK(vpn_state() == VPN_NONE && s_inits == 0);
    memset(s_psk, 'A', 100); // too long to be read
    s_psk[100] = '\0';
    CHECK(vpn_psk() == SECRET_BAD);
    run_task(2);
    CHECK(vpn_state() == VPN_NONE && s_inits == 0);
    CHECK(vpn_set_psk(PSK)); // a new one, and it starts
    run_task(2);
    CHECK(s_inits == 1 && !strcmp(s_given.psk, PSK));
}

// Behind the passphrase like our private key: locked, the tunnel waits.
static void t_psk_locked(void)
{
    configured();
    strcpy(s_psk, PSK);
    s_vault = SECRET_LOCKED;
    vpn_start();
    run_task(2);
    CHECK(vpn_state() == VPN_LOCKED && s_inits == 0);
}

// vpn.c's copy of a key holds no byte of it any more.
static bool wiped(const char *key)
{
    if (!key) return false;
    for (int i = 0; i < 45; i++)
        if (key[i]) return false;
    return true;
}

// `passphrase forget` deletes both keys; the tunnel then can't start again,
// and vpn.c's copies of the keys must not stay behind.
static void forget_keys(int round)
{
    if (round == 3) {
        s_priv[0] = s_psk[0] = '\0';
        vpn_restart();
    }
}
static void t_keys_wiped_when_gone(void)
{
    configured();
    strcpy(s_psk, PSK);
    s_peer_up = ESP_OK;
    s_meanwhile = forget_keys;
    vpn_start();
    run_task(6);
    CHECK(s_inits == 1 && !strcmp(s_given.psk, PSK) && s_disconnects == 1);
    CHECK(vpn_state() == VPN_NONE && wiped(s_priv_at) && wiped(s_psk_at));
}

// A preshared key that is damaged later stops the tunnel: our private key is
// not kept for it meanwhile.
static void damage_psk(int round)
{
    if (round == 3) {
        strcpy(s_psk, "AAAA");
        vpn_restart();
    }
}
static void t_keys_wiped_when_psk_damaged(void)
{
    configured();
    strcpy(s_psk, PSK);
    s_peer_up = ESP_OK;
    s_meanwhile = damage_psk;
    vpn_start();
    run_task(6);
    CHECK(s_inits == 1 && vpn_state() == VPN_NONE && wiped(s_priv_at) && wiped(s_psk_at));
}

/* ---- Running them ------------------------------------------------------------- */
static int run(const char *name, void (*test)(void))
{
    fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
        s_test = name;
        stub_on_delay = on_delay;
        stub_on_log = on_log;
        test();
        CHECK(!s_in_tcpip);
        if (s_priv[0]) CHECK(!strstr(s_log, s_priv)); // our private key is never logged
        CHECK(!strstr(s_log, PSK));                   // nor the preshared key
        exit(s_failed != 0);
    }
    int status;
    waitpid(pid, &status, 0);
    const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    printf("%s vpn %s\n", ok ? "ok  " : "FAIL", name);
    return !ok;
}
#define RUN(t) failed += run(#t + 2, t)

int main(void)
{
    if (sodium_init() < 0) return 2;
    int failed = 0;
    RUN(t_key_made_once);
    RUN(t_key_not_replaced);
    RUN(t_key_cant_be_saved);
    RUN(t_set_refuses_addresses);
    RUN(t_set_refuses_keys);
    RUN(t_set_refuses_endpoints);
    RUN(t_set_refuses_networks);
    RUN(t_set_saves);
    RUN(t_set_flash_full);
    RUN(t_set_needs_a_key);
    RUN(t_set_takes_only_what_works);
    RUN(t_task_start);
    RUN(t_task_cant_start);
    RUN(t_not_set_up);
    RUN(t_half_configured);
    RUN(t_connects);
    RUN(t_waits_for_everything);
    RUN(t_name_lookup_waits);
    RUN(t_name_never_found);
    RUN(t_init_fails);
    RUN(t_route_fails);
    RUN(t_follows_wifi);
    RUN(t_restart_with_new_settings);
    RUN(t_hub_silent);
    RUN(t_wait_up);
    RUN(t_covers);
    RUN(t_psk_refuses);
    RUN(t_psk_set_and_off);
    RUN(t_psk_not_saved);
    RUN(t_psk_damaged);
    RUN(t_psk_locked);
    RUN(t_keys_wiped_when_gone);
    RUN(t_keys_wiped_when_psk_damaged);
    printf(failed ? "%d test(s) of vpn.c failed\n" : "vpn.c: all tests passed\n", failed);
    return failed != 0;
}
