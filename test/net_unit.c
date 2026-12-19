/*
 * PC test of main/net.c, the Wi-Fi and the network time; run by test/run.sh
 * (unit mode).
 *
 * net.c is built unchanged, as on the Tab5: the headers in test/stubs stand in
 * for ESP-IDF, ESP-Hosted, the board support and FreeRTOS, and this file fakes
 * the calls behind them: the ESP32-C6 and the networks in the air around it,
 * the settings, the clock and the clock chip. The real clock_rule.c is linked.
 *
 * The air is a list of networks (s_air): a scan reports them in that order (as
 * ESP-IDF does, strongest first), and joining one works if the password is its
 * own. Joining, leaving and the router's address come back as events, as from
 * ESP-IDF: they wait in a queue (s_queue) and reach net.c's handlers only when
 * net.c waits (xEventGroupWaitBits, vTaskDelay), as they would come from
 * ESP-IDF's own task. A test can add events of its own, in any order.
 *
 * net.c's task runs here as a function: run_task() calls it, and the loop's
 * pauses of a second or more count as rounds. During each pause, meanwhile()
 * may act as the other tasks would (the console joins a network, the TCP/IP
 * task hands over a network time), and after the rounds the test asked for, a
 * jump (longjmp) ends the task.
 *
 * What matters most: a network time sets the clock only as clock_rule.c
 * allows, and only that is saved to the clock chip; names from the air with
 * control codes never get through; a join that fails or is interrupted leaves
 * a state the task can recover from; no password ever reaches the log.
 *
 * Each test runs in a process of its own (fork): net.c keeps its state in
 * static variables that only a restart of the Tab5 would clear.
 */
#define _GNU_SOURCE
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "bsp/m5stack_tab5.h"
#include "c6_sdio_fix.h"
#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_hosted.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "esp_wifi.h"
#include "freertos/semphr.h"
#include "stubs.h"

#define RUNNING "20261218.204512" // the version that runs: the clock's floor
#define DAY     (24 * 3600)
#define SEC     1000000LL // microseconds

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

/* ---- The log: no password may ever be in it ----------------------------------- */
static char s_log[1 << 15];
static size_t s_log_len;
static void on_log(const char *tag, const char *line)
{
    const int n = snprintf(s_log + s_log_len, sizeof(s_log) - s_log_len, "%s: %s\n", tag, line);
    if (n > 0 && (size_t)n < sizeof(s_log) - s_log_len) s_log_len += (size_t)n;
}
static bool logged(const char *text)
{
    return strstr(s_log, text) != NULL;
}
static const char *s_secrets[16]; // every password a test used
static int s_nsecrets;
static const char *secret(const char *pass)
{
    if (s_nsecrets < 16) s_secrets[s_nsecrets++] = pass;
    return pass;
}

/* ---- Settings (board.c) ------------------------------------------------------- */
typedef struct {
    char ns[16], key[16], value[128];
} setting_t;
static setting_t s_settings[64];
static int s_nsettings, s_setting_writes;
// Room for so many more values; -1: no limit. As in NVS, a new value is
// written before the old one is erased, so even replacing one needs room;
// the same value again and erasing need none.
static int s_room = -1;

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
    setting_t *s = find_setting(ns, key);
    s_setting_writes++;
    if (!value) {
        if (s && s_room >= 0) s_room++;
        if (s) *s = s_settings[--s_nsettings];
        return true;
    }
    if (s && !strcmp(s->value, value)) return true;
    if (s_room == 0) return false;
    if (!s && s_room > 0) s_room--;
    if (!s) {
        if (s_nsettings == 64) abort();
        s = &s_settings[s_nsettings++];
        snprintf(s->ns, sizeof(s->ns), "%s", ns);
        snprintf(s->key, sizeof(s->key), "%s", key);
    }
    snprintf(s->value, sizeof(s->value), "%s", value);
    return true;
}
int setting_get_int(const char *key, int fallback)
{
    char t[16];
    return setting_get(MY_SETTINGS, key, t, sizeof(t)) ? atoi(t) : fallback;
}
bool setting_set_int(const char *key, int value)
{
    char t[16];
    snprintf(t, sizeof(t), "%d", value);
    return setting_set(MY_SETTINGS, key, t);
}
static const char *setting(const char *ns, const char *key) // NULL: not set
{
    const setting_t *s = find_setting(ns, key);
    return s ? s->value : NULL;
}
static void set(const char *ns, const char *key, const char *value)
{
    setting_set(ns, key, value);
    s_setting_writes--; // the test's own doesn't count
}

/* ---- The clock and the clock chip ---------------------------------------------- */
// The system clock runs with esp_timer (stub_now_us): it is that plus s_clock_us.
static int64_t s_clock_us;
static int s_settime; // settimeofday() calls
static struct timeval s_settime_tv;
static int s_rtc_sets;  // board_clock_from_network() calls
static int64_t s_rtc;   // what the clock chip was given then
static int64_t s_floor; // clock_floor() of the running version

time_t time(time_t *out)
{
    const time_t now = (time_t)((s_clock_us + stub_now_us) / SEC);
    if (out) *out = now;
    return now;
}
int settimeofday(const struct timeval *tv, const struct timezone *tz)
{
    (void)tz;
    s_settime++;
    s_settime_tv = *tv;
    s_clock_us = tv->tv_sec * SEC + tv->tv_usec - stub_now_us;
    return 0;
}
static void set_clock(int64_t seconds) // what time() returns now
{
    s_clock_us = seconds * SEC - stub_now_us;
}
void board_clock_from_network(void)
{
    s_rtc_sets++;
    s_rtc = time(NULL);
}
const esp_app_desc_t *esp_app_get_description(void)
{
    static const esp_app_desc_t d = {.version = RUNNING, .date = "Dec 18 2026"};
    return &d;
}

static sntp_sync_status_t s_sync_status;
static int s_sntp_inits;
static esp_err_t s_sntp_err;
static char s_sntp_server[64];
void sntp_set_sync_status(sntp_sync_status_t status)
{
    s_sync_status = status;
}
esp_err_t esp_netif_sntp_init(const esp_sntp_config_t *config)
{
    s_sntp_inits++;
    CHECK(config->num_of_servers == 1 && config->servers[0]);
    snprintf(s_sntp_server, sizeof(s_sntp_server), "%s", config->servers[0]);
    return s_sntp_err;
}

/* ---- Powering the ESP32-C6 and starting its Wi-Fi ------------------------------- */
static esp_err_t s_power_err, s_wifi_init_err, s_mode_err, s_start_err, s_netif_err;
static int s_hosted_init_ret, s_hosted_connect_ret;
static bool s_no_expander;
static int s_steps;                    // each call below counts one more
static int s_fixed_at, s_wifi_init_at; // when c6_sdio_fix_apply() and esp_wifi_init() came
static int s_antenna_dir = -1, s_antenna_level = -1;
static wifi_mode_t s_mode;
static bool s_started;
static char s_expander; // stands for the I/O expander

esp_err_t bsp_feature_enable(bsp_feature_t feature, bool enable)
{
    s_steps++;
    CHECK(feature == BSP_FEATURE_WIFI && enable);
    return s_power_err;
}
esp_io_expander_handle_t bsp_io_expander_init(void)
{
    return s_no_expander ? NULL : (esp_io_expander_handle_t)&s_expander;
}
esp_err_t esp_io_expander_set_dir(esp_io_expander_handle_t h, uint32_t pins,
                                  esp_io_expander_dir_t dir)
{
    CHECK(h == (esp_io_expander_handle_t)&s_expander && pins == IO_EXPANDER_PIN_NUM_0);
    s_antenna_dir = dir;
    return ESP_OK;
}
esp_err_t esp_io_expander_set_level(esp_io_expander_handle_t h, uint32_t pins, uint8_t level)
{
    CHECK(h == (esp_io_expander_handle_t)&s_expander && pins == IO_EXPANDER_PIN_NUM_0);
    s_antenna_level = level;
    return ESP_OK;
}
int esp_hosted_init(void)
{
    s_steps++;
    return s_hosted_init_ret;
}
int esp_hosted_connect_to_slave(void)
{
    s_steps++;
    return s_hosted_connect_ret;
}
void c6_sdio_fix_apply(void)
{
    s_fixed_at = ++s_steps;
}
esp_err_t esp_wifi_init(const wifi_init_config_t *config)
{
    s_wifi_init_at = ++s_steps;
    return s_wifi_init_err;
}
esp_err_t esp_wifi_set_mode(wifi_mode_t mode)
{
    s_steps++;
    s_mode = mode;
    return s_mode_err;
}
esp_err_t esp_wifi_start(void)
{
    s_steps++;
    s_started = s_start_err == ESP_OK;
    return s_start_err;
}

/* ---- Events ------------------------------------------------------------------- */
const esp_event_base_t WIFI_EVENT = "WIFI_EVENT", IP_EVENT = "IP_EVENT";
static esp_event_handler_t s_on_wifi, s_on_ip;
static int32_t s_wifi_ids = 99, s_ip_ids = 99;
static char s_netif;

esp_err_t esp_netif_init(void)
{
    return s_netif_err;
}
esp_err_t esp_event_loop_create_default(void)
{
    return ESP_OK;
}
esp_netif_t *esp_netif_create_default_wifi_sta(void)
{
    return (esp_netif_t *)&s_netif;
}
esp_err_t esp_event_handler_register(esp_event_base_t base, int32_t id, esp_event_handler_t handler,
                                     void *arg)
{
    if (base == WIFI_EVENT) s_on_wifi = handler, s_wifi_ids = id;
    if (base == IP_EVENT) s_on_ip = handler, s_ip_ids = id;
    return ESP_OK;
}

typedef struct {
    bool ip;        // IP_EVENT_STA_GOT_IP, else a WIFI_EVENT
    int32_t id;     // the WIFI_EVENT
    uint8_t reason; // of a disconnect
    uint8_t host;   // of the address 192.0.2.host
} event_t;
static event_t s_queue[64];
static int s_nqueue, s_delivered;

static void queue(event_t e)
{
    if (s_nqueue == 64) abort(); // a loop that never ends
    s_queue[s_nqueue++] = e;
}
static void queue_disconnect(uint8_t reason)
{
    queue((event_t){.id = WIFI_EVENT_STA_DISCONNECTED, .reason = reason});
}
static void queue_ip(uint8_t host)
{
    queue((event_t){.ip = true, .host = host});
}

// One event from the queue to net.c's handler, as ESP-IDF's event task would.
static bool deliver(void)
{
    if (!s_nqueue) return false;
    const event_t e = s_queue[0];
    memmove(s_queue, s_queue + 1, --s_nqueue * sizeof(event_t));
    s_delivered++;
    if (e.ip) {
        ip_event_got_ip_t d = {.esp_netif = (esp_netif_t *)&s_netif};
        const uint8_t addr[4] = {192, 0, 2, e.host};
        memcpy(&d.ip_info.ip.addr, addr, 4); // network order, as on the board
        s_on_ip(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, &d);
    } else if (e.id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t d = {.reason = e.reason, .rssi = -90};
        s_on_wifi(NULL, WIFI_EVENT, e.id, &d);
    } else {
        s_on_wifi(NULL, WIFI_EVENT, e.id, NULL); // only a disconnect has data that net.c reads
    }
    return true;
}

/* ---- The networks in the air ---------------------------------------------------- */
typedef struct {
    uint8_t ssid[33];
    char pass[65];
    int8_t rssi;
    uint8_t channel;
    wifi_auth_mode_t auth;
    bool ax;
    bool hidden; // not in a scan, but can be joined by name
    bool silent; // never answers a join
    uint8_t ssid33; // the record's last name byte: 0, unless a test wants a name without its end
} air_t;
static air_t s_air[40];
static int s_nair;

static air_t *air(const char *ssid, const char *pass, int rssi)
{
    if (s_nair == 40) abort();
    air_t *a = &s_air[s_nair++];
    *a = (air_t){
        .rssi = (int8_t)rssi, .channel = 6, .auth = pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN};
    memcpy(a->ssid, ssid, strnlen(ssid, 32));
    snprintf(a->pass, sizeof(a->pass), "%s", pass);
    return a;
}

static esp_err_t s_scan_err, s_records_err, s_config_err, s_connect_err, s_info_err;
static int s_scans, s_configs, s_connects, s_disconnects, s_infos;
static uint16_t s_scan_room; // how many records net.c had room for
static wifi_config_t s_cfg;  // the last configuration net.c set
static int s_on = -1;        // the network (in s_air) we are on; -1: none
static uint8_t s_late[8];    // disconnects that come in just after the next set_config
static int s_nlate;
static uint8_t s_early[8]; // and those handled while it is on its way
static int s_nearly;
static uint8_t s_tried[32][33]; // the name set at each connect
static wifi_ps_type_t s_ps = WIFI_PS_MIN_MODEM;

esp_err_t esp_wifi_scan_start(const wifi_scan_config_t *config, bool block)
{
    s_scans++;
    CHECK(config == NULL && block);
    return s_scan_err;
}
esp_err_t esp_wifi_scan_get_ap_records(uint16_t *n, wifi_ap_record_t *records)
{
    s_scan_room = *n;
    if (s_records_err) return s_records_err;
    int k = 0;
    for (int i = 0; i < s_nair && k < *n; i++) {
        if (s_air[i].hidden) continue;
        wifi_ap_record_t *r = &records[k++];
        *r = (wifi_ap_record_t){.primary = s_air[i].channel,
                                .rssi = s_air[i].rssi,
                                .authmode = s_air[i].auth,
                                .phy_11ax = s_air[i].ax};
        memcpy(r->ssid, s_air[i].ssid, 32);
        r->ssid[32] = s_air[i].ssid33;
    }
    *n = (uint16_t)k;
    return ESP_OK;
}
esp_err_t esp_wifi_set_config(wifi_interface_t interface, wifi_config_t *conf)
{
    s_configs++;
    CHECK(interface == WIFI_IF_STA);
    // The C6 doesn't have the new configuration yet: the event task runs
    // first, as it may on the board, where it has the higher priority.
    for (int i = 0; i < s_nearly; i++) {
        queue_disconnect(s_early[i]);
        while (deliver()) {
        }
    }
    s_nearly = 0;
    s_cfg = *conf;
    for (int i = 0; i < s_nlate; i++)
        queue_disconnect(s_late[i]);
    s_nlate = 0;
    return s_config_err;
}
// Finds the configured network by all 32 bytes of its name, and answers as a
// router would: an address, or a refusal.
esp_err_t esp_wifi_connect(void)
{
    s_connects++;
    if (s_connects <= 32) memcpy(s_tried[s_connects - 1], s_cfg.sta.ssid, 32);
    if (s_connect_err) return s_connect_err;
    const size_t len = strnlen((const char *)s_cfg.sta.ssid, 32);
    for (int i = 0; i < s_nair; i++) {
        air_t *a = &s_air[i];
        if (strlen((const char *)a->ssid) != len || memcmp(a->ssid, s_cfg.sta.ssid, len)) continue;
        if (a->silent) return ESP_OK;
        const size_t plen = strnlen((const char *)s_cfg.sta.password, 64);
        if (a->auth < s_cfg.sta.threshold.authmode) {
            queue_disconnect(WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD);
        } else if (a->auth != WIFI_AUTH_OPEN &&
                   (strlen(a->pass) != plen || memcmp(a->pass, s_cfg.sta.password, plen))) {
            queue_disconnect(WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT);
        } else {
            s_on = i;
            queue((event_t){.id = WIFI_EVENT_STA_CONNECTED});
            queue_ip((uint8_t)(10 + i));
        }
        return ESP_OK;
    }
    queue_disconnect(WIFI_REASON_NO_AP_FOUND);
    return ESP_OK;
}
esp_err_t esp_wifi_disconnect(void)
{
    s_disconnects++;
    if (s_on >= 0) queue_disconnect(WIFI_REASON_ASSOC_LEAVE);
    s_on = -1;
    return ESP_OK;
}
esp_err_t esp_wifi_set_ps(wifi_ps_type_t type)
{
    s_ps = type;
    return ESP_OK;
}
esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *info)
{
    s_infos++;
    if (s_info_err || s_on < 0) return ESP_FAIL;
    *info = (wifi_ap_record_t){.rssi = s_air[s_on].rssi};
    return ESP_OK;
}
// The router drops us, for this reason.
static void drop(uint8_t reason)
{
    s_on = -1;
    queue_disconnect(reason);
}

/* ---- Running net.c's task ------------------------------------------------------- */
static jmp_buf s_task_jump;
static int s_round, s_rounds;
static void (*s_meanwhile)(int round);
static net_state_t s_state_at[64]; // net_info().state at the end of each round
static int s_connects_at[64];      // and how often a join was asked of the C6 by then
static int s_rssi_at[64];
enum { TASK_RUNS = 1, TASK_ENDED };

// Events arrive while net.c waits. A pause of a second or more is one round of
// the task's loop: then the other tasks may do their part.
static void on_delay(TickType_t ticks)
{
    while (deliver()) {
    }
    if (ticks < 1000) return;
    s_round++;
    if (s_meanwhile) s_meanwhile(s_round);
    while (deliver()) {
    }
    if (s_round < 64) {
        s_state_at[s_round] = net_info().state;
        s_connects_at[s_round] = s_connects;
        s_rssi_at[s_round] = net_info().rssi;
    }
    if (s_round >= s_rounds) longjmp(s_task_jump, TASK_RUNS);
}
static void on_task_end(void)
{
    longjmp(s_task_jump, TASK_ENDED);
}
// Runs net.c's task until it has paused so many times, or ended itself.
static int run_task(int rounds)
{
    s_round = 0;
    s_rounds = rounds;
    const int end = setjmp(s_task_jump);
    if (end == 0) stub_task_fn(NULL);
    return end;
}
// net_start() and its task up to its first pause: the radio is up and the
// saved networks are loaded (and the best one joined, if any).
static void start(int rounds)
{
    net_start();
    CHECK(run_task(rounds) == TASK_RUNS);
}
static bool radio_free(void)
{
    for (int i = 0; i < stub_nmutexes; i++)
        if (stub_mutexes[i]->held) return false;
    return true;
}
static bool saved_is(int i, const char *ssid, const char *pass)
{
    char s[8], p[8];
    snprintf(s, sizeof(s), "s%d", i);
    snprintf(p, sizeof(p), "p%d", i);
    if (!ssid) return !setting("wifi", s) && !setting("wifi", p);
    return setting("wifi", s) && !strcmp(setting("wifi", s), ssid) && setting("wifi", p) &&
           !strcmp(setting("wifi", p), pass);
}
static void save(int i, const char *ssid, const char *pass)
{
    char k[8];
    snprintf(k, sizeof(k), "s%d", i);
    set("wifi", k, ssid);
    k[0] = 'p';
    set("wifi", k, secret(pass));
}

/* ---- Starting the radio ------------------------------------------------------- */
static void t_start(void)
{
    net_start();
    CHECK(s_wifi_ids == ESP_EVENT_ANY_ID && s_ip_ids == IP_EVENT_STA_GOT_IP);
    CHECK(stub_task_fn && !strcmp(stub_task_name, "net") && stub_task_stack == 6144);
    CHECK(net_info().state == NET_OFF);
    CHECK(run_task(1) == TASK_RUNS);
    net_info_t n = net_info();
    CHECK(n.state == NET_IDLE && !n.ssid[0] && !n.ip[0]);
    CHECK(s_antenna_dir == IO_EXPANDER_OUTPUT && s_antenna_level == 0); // the antenna inside
    CHECK(s_fixed_at && s_fixed_at < s_wifi_init_at); // the C6 is fixed before data flows
    CHECK(s_mode == WIFI_MODE_STA && s_started);
    CHECK(s_scans == 0 && s_connects == 0); // nothing saved: nothing to look for
    // Nothing saved and no link: nothing to wait for, and no time passes
    const int64_t before = stub_now_us;
    CHECK(!net_wait_up(60000) && stub_now_us == before);
    char names[NET_MAX_SAVED][33];
    CHECK(net_saved(names) == 0 && !net_is_saved("home"));
}

static void t_no_expander(void)
{
    s_no_expander = true;
    start(1);
    CHECK(net_info().state == NET_IDLE && s_antenna_dir == -1 && s_antenna_level == -1);
}

// Each step of starting the C6 can fail: then the task ends, and everything that
// waits for the radio gives up in time instead of hanging.
static void radio_fails(void)
{
    save(0, "home", "pw-home-1");
    air("home", "pw-home-1", -50);
    net_start();
    CHECK(run_task(5) == TASK_ENDED);
    CHECK(net_info().state == NET_FAILED);
    CHECK(!net_wait_up(60000));
    net_ap_t aps[4];
    const int64_t before = stub_now_us;
    CHECK(net_scan(aps, 4) == -1 && stub_now_us - before == 15 * SEC);
    CHECK(!net_join("home", "pw-home-1", NULL) && s_connects == 0 && s_scans == 0);
    CHECK(s_setting_writes == 0 && radio_free());
}
static void t_power_fails(void)
{
    s_power_err = ESP_FAIL;
    radio_fails();
    CHECK(s_steps == 1);
}
static void t_hosted_fails(void)
{
    s_hosted_init_ret = -1;
    radio_fails();
    CHECK(!s_fixed_at && !s_wifi_init_at);
}
static void t_c6_link_fails(void)
{
    s_hosted_connect_ret = -1;
    radio_fails();
    CHECK(!s_fixed_at && !s_wifi_init_at);
}
static void t_wifi_init_fails(void)
{
    s_wifi_init_err = ESP_ERR_NO_MEM;
    radio_fails();
    CHECK(s_mode == WIFI_MODE_NULL);
}
static void t_mode_fails(void)
{
    s_mode_err = ESP_FAIL;
    radio_fails();
    CHECK(!s_started);
}
static void t_wifi_start_fails(void)
{
    s_start_err = ESP_FAIL;
    radio_fails();
}

static void t_netif_fails(void)
{
    s_netif_err = ESP_ERR_NO_MEM;
    fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
        fclose(stderr); // the stub's message is expected here
        net_start();
        _exit(0);
    }
    int status;
    waitpid(pid, &status, 0);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT); // as ESP_ERROR_CHECK on the board
}

/* ---- Joining at start and staying on ------------------------------------------ */
static void t_joins_saved_network(void)
{
    save(0, "home", "pw-home-1");
    air("home", "pw-home-1", -55);
    start(3);
    const net_info_t n = net_info();
    CHECK(n.state == NET_UP && !strcmp(n.ssid, "home") && !strcmp(n.ip, "192.0.2.10") &&
          n.rssi == -55);
    CHECK(net_wait_up(0));
    CHECK(s_cfg.sta.threshold.authmode == WIFI_AUTH_WPA2_PSK &&
          s_cfg.sta.sae_pwe_h2e == WPA3_SAE_PWE_BOTH);
    CHECK(!memcmp(s_cfg.sta.ssid, "home", 5) && !memcmp(s_cfg.sta.password, "pw-home-1", 10));
    CHECK(s_ps == WIFI_PS_NONE); // keystrokes are answered at once
    CHECK(s_connects == 1 && s_sntp_inits == 1 && !strcmp(s_sntp_server, "pool.ntp.org"));
    CHECK(logged("Connected to \"home\", address 192.0.2.10"));
    CHECK(s_setting_writes == 0); // joining a known network saves nothing
    CHECK(radio_free());
}

// Names of 32 bytes and passwords of 64, the most Wi-Fi allows, both ways:
// loaded from the settings, and handed to the C6 without a NUL at the end.
static void t_full_length(void)
{
    const char *name = "0123456789abcdefghijklmnopqrstuv";
    const char *pass = "0123456789012345678901234567890123456789012345678901234567890123";
    CHECK(strlen(name) == 32 && strlen(pass) == 64);
    save(0, name, pass);
    air(name, pass, -60);
    start(2);
    CHECK(net_info().state == NET_UP && !strcmp(net_info().ssid, name));
    CHECK(!memcmp(s_cfg.sta.ssid, name, 32) && !memcmp(s_cfg.sta.password, pass, 64));
    char names[NET_MAX_SAVED][33];
    CHECK(net_saved(names) == 1 && !strcmp(names[0], name) && net_is_saved(name));
    // and the same when typed at the console
    air("abcdefghijklmnopqrstuvwxyz012345",
        secret("6543210987654321098765432109876543210987654321098765432109876543"), -70);
    CHECK(net_join((char *)s_air[1].ssid, s_air[1].pass, NULL));
    CHECK(saved_is(0, (char *)s_air[1].ssid, s_air[1].pass) && saved_is(1, name, pass));
}

// Of those in range, the strongest; one not in the scan only after them.
static void t_joins_strongest_known(void)
{
    save(0, "cafe", "pw-cafe-1"); // the newest
    save(1, "home", "pw-home-1");
    save(2, "attic", "pw-attic-1"); // hidden, or away
    air("home", "pw-home-1", -40);
    air("stranger", "", -45);
    air("cafe", "pw-cafe-1", -70);
    start(2);
    CHECK(net_info().state == NET_UP && !strcmp(net_info().ssid, "home") && s_connects == 1);
}

// A network that is hidden (not in a scan) is still tried by its name.
static void t_hidden_network(void)
{
    save(0, "attic", "pw-attic-1");
    save(1, "loft", "pw-loft-1");
    air("loft", "pw-loft-1", -60)->hidden = true;
    start(4);
    // first the newest, "attic": not there; then "loft", which has failed less often
    CHECK(net_info().state == NET_UP && !strcmp(net_info().ssid, "loft"));
    CHECK(s_connects == 6); // attic: 1 and 4 more tries; loft: 1
}

static const char *s_problem;
static void note_problem(int round)
{
    if (round == 1) s_problem = net_problem();
}
// A network whose password has changed doesn't keep us from the others: the
// one that has failed less often goes first.
static void t_wrong_password_moves_on(void)
{
    save(0, "home", secret("pw-home-OLD"));
    save(1, "cafe", "pw-cafe-1");
    air("home", "pw-home-NEW", -40);
    air("cafe", "pw-cafe-1", -70);
    s_meanwhile = note_problem;
    start(2);
    CHECK(s_state_at[1] == NET_IDLE && s_connects_at[1] == 5); // one, and four more tries
    CHECK(!strcmp(s_problem, "wrong password?"));
    CHECK(net_info().state == NET_UP && !strcmp(net_info().ssid, "cafe") && s_connects == 6);
}

static void fix_cafe(int round)
{
    if (round == 2)
        snprintf(s_air[1].pass, sizeof(s_air[1].pass), "pw-cafe-1"); // the router is set back
}
// Joining at start: each saved network fails once, then all are tried again.
static void t_all_fail_then_one_works(void)
{
    save(0, "home", "pw-home-1");
    save(1, "cafe", "pw-cafe-1");
    air("home", "pw-home-2", -40);
    air("cafe", "pw-cafe-2", -50);
    s_meanwhile = fix_cafe;
    start(4);
    CHECK(s_state_at[2] == NET_IDLE && s_connects_at[2] == 10);
    // then home (the stronger) once more, and cafe, which has failed less often now
    CHECK(s_state_at[3] == NET_IDLE && s_connects_at[3] == 15);
    CHECK(net_info().state == NET_UP && !strcmp(net_info().ssid, "cafe") && s_connects == 16);
}

static void lose_link(int round)
{
    if (round == 3) drop(WIFI_REASON_BEACON_TIMEOUT);
}
// A lost link is left to the task, which joins again, in its own time.
static void t_link_lost_rejoins(void)
{
    save(0, "home", "pw-home-1");
    air("home", "pw-home-1", -55);
    s_meanwhile = lose_link;
    start(4);
    CHECK(s_state_at[2] == NET_UP && s_state_at[3] == NET_IDLE);
    CHECK(s_connects_at[3] == 1); // no reconnect from the event: the task picks again
    CHECK(net_info().state == NET_UP && s_connects == 2 && net_info().ip[0]);
}

static void hold_radio(int round)
{
    if (round == 3) drop(WIFI_REASON_BEACON_TIMEOUT);
    if (round == 3) stub_mutexes[0]->held = 1; // the console scans
    if (round == 6) stub_mutexes[0]->held = 0;
}
// While the console holds the radio, the task doesn't wait for it (it would
// stop reading the signal and copying the time) and doesn't join.
static void t_radio_busy(void)
{
    save(0, "home", "pw-home-1");
    air("home", "pw-home-1", -55);
    s_meanwhile = hold_radio;
    start(7);
    CHECK(s_state_at[6] == NET_IDLE && s_connects_at[6] == 1 && s_scans == 2);
    CHECK(net_info().state == NET_UP && s_connects == 2 && radio_free());
}

static void signal_changes(int round)
{
    if (round == 1) s_sntp_err = ESP_OK;
    if (round == 12) s_air[0].rssi = 5; // very close: slightly above 0 happens
    if (round == 20) s_info_err = ESP_FAIL, s_air[0].rssi = -70; // the C6 doesn't answer
}
// The signal strength is asked every 5 s, not every second; SNTP starts once.
static void t_signal_and_sntp(void)
{
    save(0, "home", "pw-home-1");
    air("home", "pw-home-1", -128); // the weakest a record can say
    s_sntp_err = ESP_FAIL;          // the first start of SNTP fails: tried again
    s_meanwhile = signal_changes;
    start(30);
    CHECK(s_rssi_at[11] == -128 && s_rssi_at[19] == 5);
    CHECK(net_info().rssi == 5); // the old value stays
    CHECK(s_sntp_inits == 2);
    CHECK(s_infos >= 4 && s_infos <= 7);
}

/* ---- The console: joining, saving, forgetting ---------------------------------- */
static void t_console_join(void)
{
    air("cafe", "pw-cafe-1", -60);
    air("library", "", -65);
    start(1);
    CHECK(net_join("cafe", secret("pw-cafe-1"), NULL));
    CHECK(net_info().state == NET_UP && !strcmp(net_info().ip, "192.0.2.10"));
    CHECK(saved_is(0, "cafe", "pw-cafe-1") && net_is_saved("cafe"));
    // an open network: no password, and none asked of it
    CHECK(net_join("library", "", NULL));
    CHECK(s_cfg.sta.threshold.authmode == WIFI_AUTH_OPEN && !s_cfg.sta.password[0]);
    CHECK(saved_is(0, "library", "") && saved_is(1, "cafe", "pw-cafe-1"));
    // NULL: the remembered password
    CHECK(net_join("cafe", NULL, NULL) && !memcmp(s_cfg.sta.password, "pw-cafe-1", 10));
    CHECK(saved_is(0, "cafe", "pw-cafe-1") && saved_is(1, "library", "") &&
          saved_is(2, NULL, NULL));
    CHECK(radio_free());
}

static void t_console_join_fails(void)
{
    air("cafe", "pw-cafe-1", -60);
    air("open", "", -60);
    start(1);
    CHECK(!net_join("cafe", secret("pw-cafe-WRONG"), NULL));
    CHECK(!strcmp(net_problem(), "wrong password?"));
    CHECK(net_info().state == NET_IDLE && !net_info().ssid[0]);
    CHECK(!net_is_saved("cafe") && s_setting_writes == 0);
    CHECK(!net_join("nowhere", "pw-nowhere-1", NULL));
    CHECK(!strcmp(net_problem(), "not found (too far away, or 5 GHz only?)"));
    // an open network given a password: it would accept no password at all
    CHECK(!net_join("open", "pw-open-1", NULL));
    CHECK(!strcmp(net_problem(),
                  "its security type isn't supported (WPA2 or WPA3 with a password, or open)"));
    // NULL for one never saved: no password
    CHECK(!net_join("cafe", NULL, NULL) && !s_cfg.sta.password[0]);
    CHECK(s_setting_writes == 0 && radio_free());
}

// A router that never answers: given up after 25 s, and left alone.
static void t_join_times_out(void)
{
    air("slow", "pw-slow-1", -60)->silent = true;
    start(1);
    const int64_t before = stub_now_us;
    CHECK(!net_join("slow", secret("pw-slow-1"), NULL));
    CHECK(stub_now_us - before >= 25 * SEC && stub_now_us - before < 26 * SEC);
    CHECK(!strcmp(net_problem(), "no answer"));
    CHECK(net_info().state == NET_IDLE && s_disconnects == 2);
    // its address comes after all, too late: it changes nothing
    queue_ip(99);
    deliver();
    CHECK(net_info().state == NET_IDLE && !net_info().ip[0]);
    CHECK(!net_wait_up(1000));
}

static void t_join_calls_fail(void)
{
    air("cafe", "pw-cafe-1", -60);
    start(1);
    s_config_err = ESP_ERR_INVALID_ARG;
    CHECK(!net_join("cafe", "pw-cafe-1", NULL) && s_connects == 0);
    s_config_err = ESP_OK;
    s_connect_err = ESP_FAIL;
    CHECK(!net_join("cafe", "pw-cafe-1", NULL) && s_connects == 1);
    CHECK(net_info().state == NET_IDLE && s_setting_writes == 0 && radio_free());
    s_connect_err = ESP_OK;
    CHECK(net_join("cafe", "pw-cafe-1", NULL));
}

// Switching from one network to another: the old one's goodbye must not count
// as a failure of the new one, nor bring the old one back.
static void t_switch_networks(void)
{
    save(0, "home", "pw-home-1");
    air("home", "pw-home-1", -50);
    air("cafe", "pw-cafe-1", -60);
    start(2);
    CHECK(!strcmp(net_info().ssid, "home"));
    const int connects = s_connects;
    CHECK(net_join("cafe", "pw-cafe-1", NULL));
    CHECK(s_connects == connects + 1 && !strcmp(net_info().ssid, "cafe") &&
          !strcmp(net_info().ip, "192.0.2.11"));
    CHECK(saved_is(0, "cafe", "pw-cafe-1") && saved_is(1, "home", "pw-home-1"));
}

// The old link's goodbye comes late, while the new join already runs: it uses
// one of the tries, but the join still works.
static void t_late_goodbye(void)
{
    air("cafe", "pw-cafe-1", -60);
    start(1);
    s_late[s_nlate++] = WIFI_REASON_ASSOC_LEAVE;
    s_late[s_nlate++] = WIFI_REASON_BEACON_TIMEOUT;
    // delivered before the join's own: two tries go, the third works
    CHECK(net_join("cafe", "pw-cafe-1", NULL) && s_connects == 3);
    // events that net.c doesn't look at change nothing
    queue((event_t){.id = WIFI_EVENT_STA_START});
    queue((event_t){.id = WIFI_EVENT_SCAN_DONE});
    while (deliver()) {
    }
    CHECK(net_info().state == NET_UP);
}

// The old network's goodbye comes even later, while the new network is on its
// way to the C6: the next try must still be for the new one, not the old.
static void t_late_goodbye_before_config(void)
{
    save(0, "home", "pw-home-1");
    air("home", "pw-home-1", -50);
    air("cafe", "pw-cafe-1", -60);
    start(2);
    CHECK(net_info().state == NET_UP && !strcmp(net_info().ssid, "home"));
    const int connects = s_connects;
    s_early[s_nearly++] = WIFI_REASON_BEACON_TIMEOUT;
    CHECK(net_join("cafe", "pw-cafe-1", NULL));
    CHECK(!strcmp(net_info().ssid, "cafe") && !strcmp(net_info().ip, "192.0.2.11"));
    CHECK(s_connects > connects);
    for (int i = connects; i < s_connects && i < 32; i++)
        CHECK(!memcmp(s_tried[i], "cafe", 5));
    while (deliver()) {
    }
    CHECK(net_info().state == NET_UP && !strcmp(net_info().ip, "192.0.2.11"));
}

// Disconnects while joining: four more tries, then it gives up.
static void t_flaky_router(void)
{
    air("flaky", "pw-flaky-1", -60);
    start(1);
    s_air[0].silent = true;
    for (int i = 0; i < 4; i++)
        s_late[s_nlate++] = WIFI_REASON_BEACON_TIMEOUT;
    // the first four get a new try each; the fifth ends it
    s_late[s_nlate++] = WIFI_REASON_HANDSHAKE_TIMEOUT;
    CHECK(!net_join("flaky", "pw-flaky-1", NULL));
    CHECK(s_connects == 5 && !strcmp(net_problem(), "wrong password?"));
    CHECK(net_info().state == NET_IDLE);
}

// At most eight are kept, newest first; the oldest goes.
static void t_saved_full(void)
{
    start(1);
    char name[16], pass[24];
    for (int i = 0; i < 9; i++) {
        snprintf(name, sizeof(name), "net%d", i);
        snprintf(pass, sizeof(pass), "pw-net-%d", i);
        air(name, pass, -60 - i);
        CHECK(net_join(name, pass, NULL));
    }
    char names[NET_MAX_SAVED][33];
    CHECK(net_saved(names) == NET_MAX_SAVED);
    CHECK(!strcmp(names[0], "net8") && !strcmp(names[7], "net1") && !net_is_saved("net0"));
    CHECK(saved_is(0, "net8", "pw-net-8") && saved_is(7, "net1", "pw-net-1") &&
          saved_is(8, NULL, NULL));
    // one joined again moves to the front, once
    CHECK(net_join("net3", NULL, NULL));
    CHECK(net_saved(names) == NET_MAX_SAVED && !strcmp(names[0], "net3") &&
          !strcmp(names[1], "net8"));
    CHECK(saved_is(0, "net3", "pw-net-3") && saved_is(5, "net4", "pw-net-4") &&
          saved_is(7, "net1", "pw-net-1"));
}

// Each saved name has its own password, or neither is saved.
static bool saved_pairs_right(void)
{
    char s[14], p[14];
    bool right = true;
    for (int i = 0; i < NET_MAX_SAVED; i++) {
        snprintf(s, sizeof(s), "s%d", i);
        snprintf(p, sizeof(p), "p%d", i);
        const char *name = setting("wifi", s), *pass = setting("wifi", p);
        if (!name || !pass) {
            right &= !name && !pass;
            continue;
        }
        bool its_own = false;
        for (int a = 0; a < s_nair; a++)
            its_own |= !strcmp((char *)s_air[a].ssid, name) && !strcmp(s_air[a].pass, pass);
        right &= its_own;
    }
    return right;
}

// The settings are full while a network is added: no name is left with
// another network's password, nor without one.
static void t_saved_settings_full(void)
{
    save(0, "home", "pw-home-1");
    save(1, "cafe", "pw-cafe-1");
    air("home", "pw-home-1", -50);
    air("cafe", "pw-cafe-1", -60);
    air("attic", "pw-attic-1", -70);
    start(2);
    CHECK(net_info().state == NET_UP && !strcmp(net_info().ssid, "home"));
    for (int room = 0; room < 4; room++) {
        s_room = room;
        CHECK(net_join("attic", "pw-attic-1", NULL) && net_join("cafe", NULL, NULL));
        CHECK(saved_pairs_right());
    }
}

// net_join() says when the network it joined could not be saved, so that the
// Wi-Fi screen can tell you: after a restart it would be gone.
static void t_saved_says_so(void)
{
    save(0, "home", "pw-home-1");
    air("home", "pw-home-1", -50);
    air("attic", "pw-attic-1", -70);
    start(1);
    bool remembered = false;
    CHECK(net_join("attic", "pw-attic-1", &remembered) && remembered);
    CHECK(net_forget("attic") && !net_is_saved("attic"));
    s_room = 0;
    CHECK(net_join("attic", "pw-attic-1", &remembered) && !remembered);
    CHECK(net_is_saved("attic")); // until the next start
    remembered = true;
    CHECK(!net_join("attic", "wrong", &remembered) && remembered); // not joined: nothing to save
}

// What a save cut short leaves behind: a name without a password, an empty
// slot, a name twice. Only whole slots count, each name once, newest first.
static void t_saved_cut_short(void)
{
    save(0, "home", "pw-home-1");
    set("wifi", "s1", "cafe"); // its password never came
    save(3, "attic", "pw-attic-1");
    save(4, "home", "pw-home-0");
    set("wifi", "s5", "loft"); // open: its password is empty
    set("wifi", "p5", "");
    start(1);
    char names[NET_MAX_SAVED][33];
    CHECK(net_saved(names) == 3);
    CHECK(!strcmp(names[0], "home") && !strcmp(names[1], "attic") && !strcmp(names[2], "loft"));
}

static void t_forget(void)
{
    save(0, "home", "pw-home-1");
    save(1, "cafe", "pw-cafe-1");
    save(2, "attic", "pw-attic-1");
    air("home", "pw-home-1", -50);
    start(2);
    CHECK(net_info().state == NET_UP);
    // one we are not on: the link stays
    net_forget("cafe");
    CHECK(net_info().state == NET_UP && saved_is(0, "home", "pw-home-1") &&
          saved_is(1, "attic", "pw-attic-1"));
    CHECK(saved_is(2, NULL, NULL));
    // one never saved: nothing changes
    const int writes = s_setting_writes;
    net_forget("stranger");
    CHECK(s_setting_writes == writes && net_info().state == NET_UP);
    // the one we are on: left at once, and not joined again
    const int connects = s_connects;
    net_forget("home");
    const net_info_t n = net_info();
    CHECK(n.state == NET_IDLE && !n.ssid[0] && !n.ip[0]);
    CHECK(!net_is_saved("home") && saved_is(0, "attic", "pw-attic-1") && saved_is(1, NULL, NULL));
    while (deliver()) {
    }
    CHECK(s_connects == connects && net_info().state == NET_IDLE);
    CHECK(!strcmp(net_problem(), "no answer")); // the goodbye we asked for is no problem
    queue_disconnect(WIFI_REASON_AUTH_FAIL);    // nor what the router says after it
    deliver();
    CHECK(!strcmp(net_problem(), "no answer") && s_connects == connects);
    CHECK(radio_free());
}

/* ---- Scanning: names from strangers ---------------------------------------------- */
static void t_scan(void)
{
    char full[33];
    memset(full, 'x', 32);
    full[32] = '\0';
    air("strong", "pw-1", -20)->channel = 165;
    air("", "", -25);               // hidden
    air("esc\x1b[2Jhome", "", -30); // would clear the screen
    air("tab\tname", "pw-1", -31);
    air("del\x7fname", "pw-1", -32);
    air("bell\x07", "pw-1", -33);
    air("\x01", "pw-1", -34);
    air("csi\xc2\x9bJ", "", -36); // C1 CSI as UTF-8: a terminal may act on it
    air("raw\x9bJ", "", -37);     // the same as a raw byte
    air("over\xc1\x9b", "", -38); // overlong: "[" in two bytes
    air("cut\xc3", "", -39);      // a character broken off at the end
    air("bad\xff", "", -41);      // a byte no UTF-8 has
    air("half\xed\xa0\x80", "", -42);    // U+D800, half of a UTF-16 pair
    air("big\xf4\x90\x80\x80", "", -43); // U+110000, past the last character
    air("strong", "", -35); // the same name again, weaker
    air("caf\xc3\xa9\xf0\x9f\x90\x88", "", -40)->ax = true;
    air(full, "pw-1", -60)->auth = WIFI_AUTH_WPA3_PSK;
    air("far", "pw-1", -128);
    start(1);
    net_ap_t aps[20];
    const int n = net_scan(aps, 20);
    CHECK(n == 4);
    CHECK(!strcmp(aps[0].ssid, "strong") && aps[0].rssi == -20 && aps[0].channel == 165 &&
          !aps[0].open);
    CHECK(!strcmp(aps[1].ssid, "caf\xc3\xa9\xf0\x9f\x90\x88") && aps[1].open && aps[1].wifi6);
    CHECK(!strcmp(aps[2].ssid, full) && !aps[2].open && !aps[2].wifi6);
    CHECK(!strcmp(aps[3].ssid, "far") && aps[3].rssi == -128);
    for (int i = 0; i < n; i++)
        for (const unsigned char *p = (const unsigned char *)aps[i].ssid; *p; p++)
            CHECK(*p >= 0x20 && *p != 0x7f);
    // fewer asked for than there are
    CHECK(net_scan(aps, 2) == 2 && !strcmp(aps[1].ssid, "caf\xc3\xa9\xf0\x9f\x90\x88"));
    CHECK(net_scan(aps, 0) == 0);
    CHECK(radio_free());
}

// A record whose name fills all 33 bytes, without a 0 at the end: it is read
// as its first 32 bytes, not on into the bytes after it.
static void t_scan_name_without_end(void)
{
    char full[33];
    memset(full, 'x', 32);
    full[32] = '\0';
    air(full, "", -40)->ssid33 = 'y';
    air(full, "", -45)->ssid33 = 'z'; // the same 32 bytes: the same network
    air("after", "", -50);
    start(1);
    net_ap_t aps[4];
    CHECK(net_scan(aps, 4) == 2);
    CHECK(!strcmp(aps[0].ssid, full) && aps[0].rssi == -40 && aps[0].channel == 6);
    CHECK(!strcmp(aps[1].ssid, "after"));
}

// More networks than records: net.c says how many it has room for.
static void t_scan_crowded(void)
{
    char name[16];
    for (int i = 0; i < 40; i++) {
        snprintf(name, sizeof(name), "n%02d", i);
        air(name, "", -30 - i);
    }
    start(1);
    net_ap_t aps[40];
    CHECK(net_scan(aps, 40) == 30 && s_scan_room == 30);
    CHECK(!strcmp(aps[29].ssid, "n29"));
}

static void t_scan_fails(void)
{
    air("cafe", "", -40);
    start(1);
    net_ap_t aps[4];
    s_scan_err = ESP_FAIL;
    CHECK(net_scan(aps, 4) == -1);
    s_scan_err = ESP_OK;
    s_records_err = ESP_FAIL;
    CHECK(net_scan(aps, 4) == -1);
    s_records_err = ESP_OK;
    CHECK(net_scan(aps, 4) == 1 && radio_free());
}

// Saved networks are joined even when the scan fails: newest first.
static void t_scan_fails_at_start(void)
{
    save(0, "home", "pw-home-1");
    air("home", "pw-home-1", -40);
    s_scan_err = ESP_FAIL;
    start(1);
    CHECK(net_info().state == NET_UP);
}

/* ---- The network's time ---------------------------------------------------------- */
static int64_t s_answer; // meanwhile(): the time server's answer, in this round,
static int s_answer_round;
static bool s_answer_from_clock; // or that many seconds from the clock then
static void answer(int64_t net, int usec)
{
    struct timeval tv = {.tv_sec = net, .tv_usec = usec};
    sntp_sync_time(&tv);
}
static void answer_in_round(int round)
{
    if (round == s_answer_round) answer(s_answer + (s_answer_from_clock ? time(NULL) : 0), 0);
}
// The task copies a new time into the clock chip at its next round.
static void answer_then_round(int64_t net, bool from_clock)
{
    s_answer = net;
    s_answer_from_clock = from_clock;
    s_answer_round = 1;
    s_meanwhile = answer_in_round;
    CHECK(run_task(2) == TASK_RUNS);
}

static void t_time_before_start(void)
{
    int64_t net = 0, then = 0;
    CHECK(!net_time_refused(&net) && !net_time_take() && net_time_news(&net, &then) == CLOCK_TAKE);
}

// The clock chip kept the time: a step of seconds is taken, saved and copied.
static void t_time_small_step(void)
{
    const int64_t chip = s_floor + 10 * DAY;
    set_clock(chip);
    net_start();
    stub_now_us += 7 * SEC;
    answer(chip + 7 + 30, 250000);
    CHECK(s_settime == 1 && s_settime_tv.tv_sec == chip + 37 && s_settime_tv.tv_usec == 250000);
    CHECK(s_sync_status == SNTP_SYNC_STATUS_COMPLETED && time(NULL) == chip + 37);
    CHECK(s_rtc_sets == 0); // not from the TCP/IP task: the watch task does it
    CHECK(run_task(2) == TASK_RUNS);
    CHECK(s_rtc_sets == 1 && s_rtc >= chip + 37);
    CHECK(setting(MY_SETTINGS, "clockmoved") && !strcmp(setting(MY_SETTINGS, "clockmoved"), "30"));
    int64_t net, then;
    CHECK(!net_time_refused(&net) && net_time_news(&net, &then) == CLOCK_TAKE);
    CHECK(logged("Network time taken: +30 s from the clock"));
}

// The settings are full, so how far the network moved the clock can't be
// saved: the clock chip keeps its time, or the next start would begin a day
// further on with nothing counted, and a hostile network could add a day at
// every start. The clock itself takes the time; the next answer tries again.
static void t_time_moved_not_saved(void)
{
    const int64_t chip = s_floor + 10 * DAY;
    set_clock(chip);
    net_start();
    s_room = 0;
    answer(chip + 20 * 3600, 0);
    CHECK(s_settime == 1 && time(NULL) == chip + 20 * 3600);
    CHECK(run_task(2) == TASK_RUNS);
    CHECK(s_rtc_sets == 0 && !setting(MY_SETTINGS, "clockmoved"));
    CHECK(logged("The clock chip keeps its time"));
    s_room = -1;
    answer(time(NULL) + 5, 0);
    CHECK(run_task(2) == TASK_RUNS);
    CHECK(s_settime == 2 && s_rtc_sets == 1);
    CHECK(setting(MY_SETTINGS, "clockmoved") &&
          !strcmp(setting(MY_SETTINGS, "clockmoved"), "72005"));
}

// Steps of 20 hours, an hour apart, don't add up to more than a day.
static void t_time_steps_dont_add_up(void)
{
    const int64_t chip = s_floor + 10 * DAY;
    set_clock(chip);
    net_start();
    answer(chip + 20 * 3600, 0);
    CHECK(s_settime == 1);
    stub_now_us += 3600 * SEC;
    answer(time(NULL) + 20 * 3600, 0); // 41 hours from where the clock had been
    CHECK(s_settime == 1);
    int64_t net = 0, then = 0;
    CHECK(net_time_refused(&net) && net == chip + 41 * 3600);
    stub_now_us += 100 * SEC; // the refused time runs on
    CHECK(net_time_refused(&net) && net == chip + 41 * 3600 + 100);
    // the console hears of it once
    CHECK(net_time_news(&net, &then) == CLOCK_JUMP && net == chip + 41 * 3600 &&
          then == chip + 21 * 3600);
    CHECK(net_time_news(&net, &then) == CLOCK_TAKE);
    answer(time(NULL) + 30 * 3600, 0);
    CHECK(net_time_news(&net, &then) == CLOCK_TAKE && s_settime == 1);
    // back near the clock: taken, and nothing refused any more
    answer(time(NULL) + 60, 0);
    CHECK(s_settime == 2 && !net_time_refused(&net));
}

// What the network moved the clock chip before this start counts too.
static void t_time_moved_before(void)
{
    const int64_t chip = s_floor + 10 * DAY;
    set_clock(chip);
    set(MY_SETTINGS, "clockmoved", "80000");
    net_start();
    answer(chip + 10000, 0); // 90000 s in all: more than a day
    int64_t net, then;
    CHECK(s_settime == 0 && net_time_refused(&net) && net_time_news(&net, &then) == CLOCK_JUMP);
    answer_then_round(-10000, true); // back towards where it was: fine
    CHECK(s_settime == 1 && s_rtc_sets == 1 &&
          !strcmp(setting(MY_SETTINGS, "clockmoved"), "70000"));
    CHECK(!net_time_refused(&net));
}

// A damaged saved value is no way around the rule.
static void t_time_moved_damaged(void)
{
    const int64_t chip = s_floor + 10 * DAY;
    set_clock(chip);
    set(MY_SETTINGS, "clockmoved", "-2147483648");
    net_start();
    answer(chip - 1, 0); // a day and a second back in all
    CHECK(s_settime == 0);
    answer(chip + 1, 0);
    CHECK(s_settime == 1);
}

// The clock chip had lost the time: near the build is taken, far from it not,
// and nothing before the build ever.
static void t_time_from_nothing(void)
{
    set_clock(0);
    set(MY_SETTINGS, "clockmoved", "80000"); // from an earlier start: no longer counts
    net_start();
    stub_now_us += 3 * SEC;
    answer(s_floor + 40 * DAY, 0);
    int64_t net = 0, then = 0;
    CHECK(s_settime == 0 && net_time_refused(&net) && net == s_floor + 40 * DAY);
    CHECK(net_time_news(&net, &then) == CLOCK_JUMP && then == 3);
    answer(s_floor - 1, 0);
    CHECK(s_settime == 0 && net_time_news(&net, &then) == CLOCK_TOO_EARLY && net == s_floor - 1);
    answer(s_floor - DAY, 0); // the console heard of that kind already
    CHECK(net_time_news(&net, &then) == CLOCK_TAKE);
    CHECK(logged("before this build"));
    answer_then_round(s_floor + 10 * DAY, false);
    CHECK(s_settime == 1 && time(NULL) >= s_floor + 10 * DAY && s_rtc_sets == 1);
    CHECK(!strcmp(setting(MY_SETTINGS, "clockmoved"), "0"));
    CHECK(!net_time_refused(&net)); // the refused one is forgotten
    // from now on the clock is known: a day at most
    answer(time(NULL) + 2 * DAY, 0);
    CHECK(s_settime == 1 && net_time_refused(&net));
    answer(time(NULL) + 23 * 3600, 0); // the 80000 s of before count no more
    CHECK(s_settime == 2);
}

// You said yes in `date`: the refused time is taken as it is now, and what the
// network had moved starts again at 0.
static void t_time_taken_by_you(void)
{
    const int64_t chip = s_floor + 10 * DAY;
    set_clock(chip);
    set(MY_SETTINGS, "clockmoved", "3000");
    net_start();
    answer(chip + 3 * DAY, 500000);
    CHECK(s_settime == 0);
    stub_now_us += 42 * SEC;
    s_answer_round = 0;
    s_meanwhile = NULL;
    CHECK(net_time_take());
    CHECK(s_settime == 1 && s_settime_tv.tv_sec == chip + 3 * DAY + 42 &&
          s_settime_tv.tv_usec == 500000);
    CHECK(!net_time_take() && s_settime == 1);
    CHECK(run_task(2) == TASK_RUNS);
    CHECK(s_rtc_sets == 1 && !strcmp(setting(MY_SETTINGS, "clockmoved"), "0"));
    CHECK(logged("taken, as you said"));
    // the next answers are judged from there
    answer(time(NULL) + 23 * 3600, 0);
    CHECK(s_settime == 2);
}

// Seconds of jitter are not written to flash each hour.
static void t_time_saved_sparingly(void)
{
    const int64_t chip = s_floor + 10 * DAY;
    set_clock(chip);
    net_start();
    answer_then_round(1, true);
    CHECK(s_settime == 1 && s_rtc_sets == 1 && !setting(MY_SETTINGS, "clockmoved"));
    answer_then_round(2, true);
    CHECK(!strcmp(setting(MY_SETTINGS, "clockmoved"), "3"));
    const int writes = s_setting_writes;
    answer_then_round(-1, true);
    CHECK(s_setting_writes == writes && s_rtc_sets == 3);
    answer_then_round(-2, true); // back to 0 in all: always saved
    CHECK(!strcmp(setting(MY_SETTINGS, "clockmoved"), "0"));
}

/* ---- Running them ------------------------------------------------------------- */
static int run(const char *name, void (*test)(void))
{
    fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
        s_test = name;
        stub_on_delay = on_delay;
        stub_on_task_end = on_task_end;
        stub_on_wait = deliver;
        stub_on_log = on_log;
        s_floor = clock_floor(RUNNING, "Dec 18 2026");
        set_clock(s_floor + 20 * DAY);
        test();
        for (int i = 0; i < s_nsecrets; i++)
            CHECK(!logged(s_secrets[i]));
        exit(s_failed != 0);
    }
    int status;
    waitpid(pid, &status, 0);
    const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    printf("%s net %s\n", ok ? "ok  " : "FAIL", name);
    return !ok;
}
#define RUN(t) failed += run(#t + 2, t)

int main(void)
{
    int failed = 0;
    RUN(t_start);
    RUN(t_no_expander);
    RUN(t_power_fails);
    RUN(t_hosted_fails);
    RUN(t_c6_link_fails);
    RUN(t_wifi_init_fails);
    RUN(t_mode_fails);
    RUN(t_wifi_start_fails);
    RUN(t_netif_fails);
    RUN(t_joins_saved_network);
    RUN(t_full_length);
    RUN(t_joins_strongest_known);
    RUN(t_hidden_network);
    RUN(t_wrong_password_moves_on);
    RUN(t_all_fail_then_one_works);
    RUN(t_link_lost_rejoins);
    RUN(t_radio_busy);
    RUN(t_signal_and_sntp);
    RUN(t_console_join);
    RUN(t_console_join_fails);
    RUN(t_join_times_out);
    RUN(t_join_calls_fail);
    RUN(t_switch_networks);
    RUN(t_late_goodbye);
    RUN(t_late_goodbye_before_config);
    RUN(t_flaky_router);
    RUN(t_saved_full);
    RUN(t_saved_settings_full);
    RUN(t_saved_says_so);
    RUN(t_saved_cut_short);
    RUN(t_forget);
    RUN(t_scan);
    RUN(t_scan_name_without_end);
    RUN(t_scan_crowded);
    RUN(t_scan_fails);
    RUN(t_scan_fails_at_start);
    RUN(t_time_before_start);
    RUN(t_time_small_step);
    RUN(t_time_steps_dont_add_up);
    RUN(t_time_moved_not_saved);
    RUN(t_time_moved_before);
    RUN(t_time_moved_damaged);
    RUN(t_time_from_nothing);
    RUN(t_time_taken_by_you);
    RUN(t_time_saved_sparingly);
    printf(failed ? "%d test(s) of net.c failed\n" : "net.c: all tests passed\n", failed);
    return failed != 0;
}
