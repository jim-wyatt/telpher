/*
 * Wi-Fi, without the user interface (that is wifi_ui.c).
 *
 * The radio is the ESP32-C6 next to the ESP32-P4 (ESP-Hosted over SDIO). A
 * start-up task powers it, joins the saved network and fetches the time; the
 * shell's `wifi` command scans and joins through the functions below.
 *
 * The ESP32-P4 has no radio of its own. The ESP32-C6 is a second chip that
 * runs its own firmware and does the Wi-Fi; the two talk over SDIO, the bus
 * that SD cards use. ESP-Hosted is Espressif's software for this: on our side
 * it offers the usual esp_wifi_*() calls and forwards each to the C6.
 * c6_sdio_fix.h works around a fault in the C6's factory firmware.
 *
 * Up to 8 networks are remembered (NVS namespace "wifi", newest first). When
 * there is no connection, it scans and takes the strongest one it knows.
 * (NVS is ESP-IDF's key-value store in a flash partition of its own; board.c
 * has setting_get() and setting_set().)
 *
 * ESP-IDF reports what happens to the Wi-Fi as events: on_wifi() and on_ip()
 * below are registered for them in net_start() and run in ESP-IDF's event
 * task, not in ours. They only note what happened; the waiting is done with an
 * event group (s_events), a set of flag bits that a task can sleep on until
 * one is set.
 *
 * Works with: app.h (net_* functions), wifi_ui.c and shell.c (scan, join,
 * forget), clock_rule.c (which network time to take), board.c (settings, and
 * the clock chip that keeps the time), screen.c (shows net_info()).
 * docs/how-it-works.md: the table, and "Time".
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "app.h"
#include "bsp/m5stack_tab5.h"
#include "c6_sdio_fix.h"
#include "clock_rule.h"
#include "esp_event.h"
#include "esp_hosted.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "esp_app_desc.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/apps/sntp_opts.h"
#include "ssid.h"

static const char *TAG = "net";

#define BIT_UP     BIT0
#define BIT_FAILED BIT1
#define BIT_READY  BIT2     // the radio is running
#define BIT_RETRY  BIT3     // a join lost its link: join() tries again
static EventGroupHandle_t s_events;
// A FreeRTOS mutex: a task that takes it while another holds it waits.
static SemaphoreHandle_t s_radio;      // one scan or join at a time
static volatile net_state_t s_state = NET_OFF;
static volatile bool s_stay_off;       // a disconnect we asked for
static volatile int s_tries;
static char s_ssid[33], s_ip[16];
static volatile int s_reason;          // why the last attempt failed (wifi_err_reason_t)

typedef struct { char ssid[33], pass[65]; uint8_t fails; } known_t; // fails: joins since the last success
static known_t s_known[NET_MAX_SAVED]; // protected by s_radio, like everything that joins
static int s_nknown;
static volatile int s_rssi;

// The link is gone. While joining, join() tries a few times; then it gives up.
// A link that was up is left to net_task, which picks the best network again.
// No esp_wifi_connect() here: this runs in the event task, and the old
// network's goodbye can come late, while join() is still handing the new
// network to the C6. A connect then would go to the old one, and make the
// C6 refuse the new one ("already connecting").
static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (id != WIFI_EVENT_STA_DISCONNECTED) return;
    const wifi_event_sta_disconnected_t *e = data;
    ESP_LOGW(TAG, "Disconnected (reason %d)", e->reason);
    if (!s_stay_off) s_reason = e->reason;
    xEventGroupClearBits(s_events, BIT_UP);
    s_ip[0] = '\0';
    if (s_stay_off) return;
    if (s_state == NET_JOINING) {
        xEventGroupSetBits(s_events, ++s_tries > 4 ? BIT_FAILED : BIT_RETRY);
        return;
    }
    if (s_state == NET_UP) s_state = NET_IDLE; // lost: the watch task brings it back
}

// The router gave us an address (DHCP): only now is the network usable.
static void on_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    const ip_event_got_ip_t *e = data;
    if (s_stay_off) return; // too late: we have just given up on this network
    snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&e->ip_info.ip));
    s_state = NET_UP;
    xEventGroupSetBits(s_events, BIT_UP);
}

// Joins one network and waits up to 25 s for an address. s_stay_off keeps
// on_wifi() from counting the old network's goodbye as a failed try. Every
// connect is made here, after the new configuration is set.
static bool join(const char *ssid, const char *pass) // with s_radio held
{
    s_stay_off = true;
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(200));
    xEventGroupClearBits(s_events, BIT_UP | BIT_FAILED | BIT_RETRY);
    s_tries = 0;
    s_state = NET_JOINING;
    s_stay_off = false;
    wifi_config_t cfg = {0};
    memcpy(cfg.sta.ssid, ssid, strnlen(ssid, sizeof(cfg.sta.ssid))); // full length: no NUL at the end
    memcpy(cfg.sta.password, pass, strnlen(pass, sizeof(cfg.sta.password)));
    cfg.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN; // WPA3 is accepted too
    cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    EventBits_t bits = 0;
    const EventBits_t news = BIT_UP | BIT_FAILED | BIT_RETRY;
    const TickType_t began = xTaskGetTickCount(), limit = pdMS_TO_TICKS(25000);
    if (esp_wifi_set_config(WIFI_IF_STA, &cfg) == ESP_OK && esp_wifi_connect() == ESP_OK) {
        for (TickType_t waited = 0; !(bits & (BIT_UP | BIT_FAILED)) && waited < limit;) {
            bits = xEventGroupWaitBits(s_events, news, pdFALSE, pdFALSE, limit - waited);
            if (bits & BIT_RETRY) {
                // Cleared first: a disconnect that comes after it asks again.
                // A try that is still running answers "already connecting": no harm.
                xEventGroupClearBits(s_events, BIT_RETRY);
                esp_wifi_connect();
            }
            waited = xTaskGetTickCount() - began;
        }
    }
    if (bits & BIT_UP) {
        // Answer keystrokes at once instead of sleeping between beacons.
        esp_wifi_set_ps(WIFI_PS_NONE);
        return true;
    }
    s_stay_off = true;
    esp_wifi_disconnect();
    s_state = NET_IDLE;
    return false;
}

/* ---- Remembered networks (call with s_radio held) ------------------------------ */
// Settings "s0".."s7" hold the names, "p0".."p7" the passwords, newest first.
// A slot counts only with both. The two are written one after the other, and
// the second can fail (the settings are full) or never come (a power cut).
// So when a slot gets another name, its password is erased first: the slot is
// then empty for a moment, never a name with another network's password.
// Erasing needs no room in the settings. False: not all of it was saved.
static bool known_save(void)
{
    char s[14], p[14], had[33];
    bool all = true;
    for (int i = 0; i < NET_MAX_SAVED; i++) {
        snprintf(s, sizeof(s), "s%d", i);
        snprintf(p, sizeof(p), "p%d", i);
        const known_t *k = i < s_nknown ? &s_known[i] : NULL;
        const bool same = k && setting_get("wifi", s, had, sizeof(had)) && !strcmp(had, k->ssid);
        if (!same) all = setting_set("wifi", p, NULL) && all;
        if (k && setting_set("wifi", s, k->ssid) && setting_set("wifi", p, k->pass)) continue;
        if (k) all = false;
        // The same name keeps its old password.
        if (!same) all = setting_set("wifi", s, NULL) && all;
    }
    return all;
}

static int known_find(const char *ssid)
{
    for (int i = 0; i < s_nknown; i++)
        if (!strcmp(s_known[i].ssid, ssid)) return i;
    return -1;
}

// Skips empty slots, and a name a newer slot has already: a save cut short
// can leave both.
static void known_load(void)
{
    char key[14];
    s_nknown = 0;
    for (int i = 0; i < NET_MAX_SAVED; i++) {
        known_t *k = &s_known[s_nknown];
        snprintf(key, sizeof(key), "s%d", i);
        const bool named = setting_get("wifi", key, k->ssid, sizeof(k->ssid));
        key[0] = 'p';
        const bool whole = named && setting_get("wifi", key, k->pass, sizeof(k->pass));
        if (whole && known_find(k->ssid) < 0) s_nknown++;
    }
    if (s_nknown < NET_MAX_SAVED) memset(&s_known[s_nknown], 0, sizeof(known_t));
}

static void known_remove(int i)
{
    memmove(&s_known[i], &s_known[i + 1], (NET_MAX_SAVED - 1 - i) * sizeof(known_t));
    memset(&s_known[NET_MAX_SAVED - 1], 0, sizeof(known_t));
    s_nknown--;
}

static bool known_add(const char *ssid, const char *pass)
{
    known_t k = {0};
    strlcpy(k.ssid, ssid, sizeof(k.ssid));
    strlcpy(k.pass, pass, sizeof(k.pass));
    const int old = known_find(ssid);
    if (old >= 0) known_remove(old);
    if (s_nknown == NET_MAX_SAVED) s_nknown--; // full: the oldest goes
    memmove(&s_known[1], &s_known[0], s_nknown * sizeof(known_t));
    s_known[0] = k;
    s_nknown++;
    return known_save();
}

bool net_is_saved(const char *ssid)
{
    xSemaphoreTake(s_radio, portMAX_DELAY);
    const bool yes = known_find(ssid) >= 0;
    xSemaphoreGive(s_radio);
    return yes;
}

bool net_saved_with_password(const char *ssid)
{
    xSemaphoreTake(s_radio, portMAX_DELAY);
    const int k = known_find(ssid);
    const bool yes = k >= 0 && s_known[k].pass[0];
    xSemaphoreGive(s_radio);
    return yes;
}

int net_saved(char out[][33])
{
    xSemaphoreTake(s_radio, portMAX_DELAY);
    const int n = s_nknown;
    for (int i = 0; i < n; i++) strlcpy(out[i], s_known[i].ssid, 33);
    xSemaphoreGive(s_radio);
    return n;
}

const char *net_problem(void)
{
    switch (s_reason) {
    case WIFI_REASON_NO_AP_FOUND: return "not found (too far away, or 5 GHz only?)";
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT: case WIFI_REASON_HANDSHAKE_TIMEOUT: case WIFI_REASON_AUTH_FAIL: case WIFI_REASON_MIC_FAILURE:
        return "wrong password?";
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY: case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
        return "its security type isn't supported (WPA2 or WPA3 with a password, or open)";
    default: return "no answer";
    }
}

bool net_join(const char *ssid, const char *pass, bool *remembered)
{
    if (!(xEventGroupWaitBits(s_events, BIT_READY, pdFALSE, pdTRUE, pdMS_TO_TICKS(15000)) & BIT_READY)) return false;
    xSemaphoreTake(s_radio, portMAX_DELAY);
    char saved[65] = "";
    const int k = known_find(ssid);
    if (!pass && k >= 0) strlcpy(saved, s_known[k].pass, sizeof(saved)); // NULL: use the remembered password
    s_reason = 0;
    strlcpy(s_ssid, ssid, sizeof(s_ssid));
    const bool ok = join(ssid, pass ? pass : saved);
    if (ok) {
        const bool all = known_add(ssid, pass ? pass : saved);
        if (remembered) *remembered = all;
    } else {
        s_ssid[0] = '\0'; // the watch task goes back to a network that works
    }
    memset(saved, 0, sizeof(saved));
    xSemaphoreGive(s_radio);
    return ok;
}

bool net_forget(const char *ssid)
{
    xSemaphoreTake(s_radio, portMAX_DELAY);
    const int k = known_find(ssid);
    bool all = true;
    if (k >= 0) {
        known_remove(k);
        all = known_save();
    }
    if (!strcmp(s_ssid, ssid) && (s_state == NET_UP || s_state == NET_JOINING)) {
        s_stay_off = true;
        esp_wifi_disconnect();
        s_ssid[0] = s_ip[0] = '\0';
        s_state = NET_IDLE;
    }
    xSemaphoreGive(s_radio);
    return all;
}

// The networks in range, strongest first, each name once. Names come from
// strangers' routers, so hidden ones and those that aren't fit to show are left out.
static int scan(net_ap_t *out, int max) // with s_radio held
{
    static wifi_ap_record_t aps[30];
    uint16_t n = 30;
    const bool ok = esp_wifi_scan_start(NULL, true) == ESP_OK && esp_wifi_scan_get_ap_records(&n, aps) == ESP_OK;
    int count = 0;
    for (int i = 0; ok && i < n && count < max; i++) { // strongest first; list each name once
        // A name has 32 bytes at most; the 33rd is for the 0 that ends it.
        // ESP-Hosted copies at most 32 into a zeroed record, but what follows
        // reads up to that 0, so it is not left to another component.
        aps[i].ssid[sizeof(aps[i].ssid) - 1] = '\0';
        bool seen = !aps[i].ssid[0]; // hidden
        seen |= !ssid_fits(aps[i].ssid); // see ssid.h
        for (int k = 0; k < count; k++) seen |= !strcmp(out[k].ssid, (char *)aps[i].ssid);
        if (seen) continue;
        net_ap_t *a = &out[count++];
        strlcpy(a->ssid, (char *)aps[i].ssid, sizeof(a->ssid));
        a->rssi = aps[i].rssi;
        a->channel = aps[i].primary;
        a->open = aps[i].authmode == WIFI_AUTH_OPEN;
        a->wifi6 = aps[i].phy_11ax;
    }
    return ok ? count : -1;
}

int net_scan(net_ap_t *out, int max)
{
    if (!(xEventGroupWaitBits(s_events, BIT_READY, pdFALSE, pdTRUE, pdMS_TO_TICKS(15000)) & BIT_READY)) return -1;
    xSemaphoreTake(s_radio, portMAX_DELAY);
    const int n = scan(out, max);
    xSemaphoreGive(s_radio);
    return n;
}

// The network to try next: of those we know, the one that has failed least
// often, so that one with a new password doesn't keep us from the others. If
// equal: the strongest in range, then those not in the scan (they may be
// hidden), newest first.
static int best_known(void)
{
    static net_ap_t aps[20];
    const int found = scan(aps, 20), n = found > 0 ? found : 0;
    int best = -1;
    for (int i = 0; i < n + s_nknown; i++) {
        const int k = i < n ? known_find(aps[i].ssid) : i - n;
        if (k >= 0 && (best < 0 || s_known[k].fails < s_known[best].fails)) best = k;
    }
    return best;
}

// Only copies what is known, never asks the C6: the drawing task calls this.
net_info_t net_info(void)
{
    net_info_t i = {.state = s_state, .rssi = s_rssi};
    strlcpy(i.ssid, s_ssid, sizeof(i.ssid));
    strlcpy(i.ip, s_ip, sizeof(i.ip));
    return i;
}

bool net_wait_up(uint32_t ms)
{
    if (s_state == NET_FAILED || (s_state == NET_IDLE && !s_nknown)) return false;
    return xEventGroupWaitBits(s_events, BIT_UP, pdFALSE, pdTRUE, pdMS_TO_TICKS(ms)) & BIT_UP;
}

// Powers the C6, connects to it over SDIO and starts the Wi-Fi as a station
// (a client that joins a network, as opposed to being an access point).
static bool radio_start(void)
{
    if (bsp_feature_enable(BSP_FEATURE_WIFI, true) != ESP_OK) return false;
    esp_io_expander_handle_t exp0 = bsp_io_expander_init();
    if (exp0) { // antenna switch: internal
        esp_io_expander_set_dir(exp0, IO_EXPANDER_PIN_NUM_0, IO_EXPANDER_OUTPUT);
        esp_io_expander_set_level(exp0, IO_EXPANDER_PIN_NUM_0, 0);
    }
    vTaskDelay(pdMS_TO_TICKS(100));
    if (esp_hosted_init() != 0 || esp_hosted_connect_to_slave() != 0) return false;
    c6_sdio_fix_apply(); // or the first burst of data kills the link
    const wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    return esp_wifi_init(&cfg) == ESP_OK && esp_wifi_set_mode(WIFI_MODE_STA) == ESP_OK && esp_wifi_start() == ESP_OK;
}

/* ---- Network time ---------------------------------------------------------------
 * NTP is not authenticated, so clock_rule.c decides which time to take.
 * ESP-IDF's sntp_sync_time() would set the clock to whatever came. It is weak
 * so that an app can replace it, and this one does: the SNTP client hands
 * each answer to it (in the TCP/IP task, about once an hour), and only here is
 * the clock set. A refused time never reaches the clock.
 * (A "weak" function is a default that the linker drops when another file
 * defines a function of the same name.)
 */
// lwIP's SNTP client takes by default any answer that arrives at its port,
// from anyone. main/CMakeLists.txt builds it so that it takes only one from
// the server it asked, that repeats the time it sent: someone on the same
// Wi-Fi then has to see our question to answer it. This makes sure it did.
// (cppcheck doesn't see ESP-IDF's headers, so to it the check always fails.)
#if !defined(SNTP_CHECK_RESPONSE) || SNTP_CHECK_RESPONSE < 2 || !SNTP_COMP_ROUNDTRIP
// cppcheck-suppress preprocessorErrorDirective
#error "lwIP's SNTP must check answers: SNTP_CHECK_RESPONSE=2 and SNTP_COMP_ROUNDTRIP=1 (main/CMakeLists.txt)"
#endif
#define MOVED_KEY "clockmoved" // where s_moved is kept (group MY_SETTINGS)
static SemaphoreHandle_t s_time_lock;    // for what follows: the TCP/IP task and the console use it
static volatile bool s_new_time;         // net_task should copy the clock into the clock chip
static bool s_trusted;                   // we know where the clock should be:
static int64_t s_offset;                 // that time minus esp_timer, in seconds
static int64_t s_moved_before;           // how far the network had moved the clock chip at this start,
static int64_t s_moved, s_moved_saved;   // and now (clock_rule.h); what is saved
static bool s_refused;                   // a network time too far from it,
static int64_t s_refused_us, s_refused_at; // and esp_timer when it came, in microseconds
static int s_news;                       // CLOCK_JUMP or CLOCK_TOO_EARLY, for the console
static int64_t s_news_net, s_news_clock;
static bool s_told[CLOCK_TOO_EARLY + 1]; // the console hears of each kind once

// No network time may be earlier than the build of this app (clock_rule.h).
static int64_t build_floor(void)
{
    const esp_app_desc_t *app = esp_app_get_description();
    return clock_floor(app->version, app->date);
}

// Replaces ESP-IDF's: called by the SNTP client with each answer it accepts.
// Asks clock_judge() and sets the clock only if it says CLOCK_TAKE.
void sntp_sync_time(struct timeval *tv)
{
    const int64_t up = esp_timer_get_time(), was = time(NULL), floor = build_floor();
    xSemaphoreTake(s_time_lock, portMAX_DELAY);
    if (!s_trusted && was >= floor) { // nothing was taken yet, so the clock chip had kept the time
        s_trusted = true;
        s_offset = was - up / 1000000;
    }
    // Compared with the time we trusted at the start, not with the clock:
    // corrections of a day each, an hour apart, would otherwise add up. And
    // with what the network had moved the clock chip before this start, or
    // they would add up from one start to the next.
    const int64_t expect = up / 1000000 + s_offset;
    const clock_verdict_t v = clock_judge(tv->tv_sec, expect, s_trusted, floor, s_moved_before);
    if (v == CLOCK_TAKE) {
        s_moved = clock_moved(s_moved_before, tv->tv_sec, expect, s_trusted);
        if (!s_trusted) { // the clock begins here
            s_offset = tv->tv_sec - up / 1000000;
            s_moved_before = 0;
        }
        s_trusted = true;
        s_refused = false;
    } else if (v == CLOCK_JUMP) {
        s_refused = true;
        s_refused_us = (int64_t)tv->tv_sec * 1000000 + tv->tv_usec;
        s_refused_at = up;
    }
    if (v != CLOCK_TAKE && !s_told[v]) {
        s_told[v] = true;
        s_news = v;
        s_news_net = tv->tv_sec;
        s_news_clock = was;
    }
    xSemaphoreGive(s_time_lock);
    if (v == CLOCK_TAKE) {
        ESP_LOGI(TAG, "Network time taken: %+lld s from the clock", (long long)(tv->tv_sec - was));
    } else if (v == CLOCK_JUMP) {
        ESP_LOGW(TAG, "Network time %lld not used: %+lld s from the clock", (long long)tv->tv_sec,
                 (long long)(tv->tv_sec - expect));
    } else if (v == CLOCK_TOO_EARLY) {
        ESP_LOGW(TAG, "Network time %lld not used: before this build", (long long)tv->tv_sec);
    }
    if (v != CLOCK_TAKE) return;
    settimeofday(tv, NULL);
    sntp_set_sync_status(SNTP_SYNC_STATUS_COMPLETED);
    s_new_time = true;
}

bool net_time_refused(int64_t *net)
{
    if (!s_time_lock) return false;
    xSemaphoreTake(s_time_lock, portMAX_DELAY);
    const bool had = s_refused;
    if (had) *net = (s_refused_us + esp_timer_get_time() - s_refused_at) / 1000000; // it ran on since
    xSemaphoreGive(s_time_lock);
    return had;
}

bool net_time_take(void)
{
    if (!s_time_lock) return false;
    struct timeval tv;
    xSemaphoreTake(s_time_lock, portMAX_DELAY);
    const bool had = s_refused;
    if (had) {
        const int64_t up = esp_timer_get_time(), t = s_refused_us + up - s_refused_at;
        tv = (struct timeval){.tv_sec = t / 1000000, .tv_usec = t % 1000000};
        s_trusted = true;
        s_offset = tv.tv_sec - up / 1000000;
        s_moved_before = s_moved = 0; // you vouched for it
        s_refused = false;
    }
    xSemaphoreGive(s_time_lock);
    if (!had) return false;
    settimeofday(&tv, NULL);
    s_new_time = true;
    ESP_LOGI(TAG, "Network time %lld taken, as you said", (long long)tv.tv_sec);
    return true;
}

clock_verdict_t net_time_news(int64_t *net, int64_t *then)
{
    if (!s_time_lock) return CLOCK_TAKE;
    xSemaphoreTake(s_time_lock, portMAX_DELAY);
    const clock_verdict_t v = s_news;
    *net = s_news_net;
    *then = s_news_clock;
    s_news = CLOCK_TAKE;
    xSemaphoreGive(s_time_lock);
    return v;
}

// Saved before the clock chip is set: a power cut in between then errs on the
// side of asking you. Not for every second, to spare the flash: the clock is
// read in whole seconds, so it seems to move by one now and then. What isn't
// saved is less than 2 seconds per start. False: it could not be saved (the
// settings are full), so the clock chip must keep its time: else the next
// start would begin from a move that isn't counted, and a hostile network
// could add a day at every start.
static bool save_moved(void)
{
    xSemaphoreTake(s_time_lock, portMAX_DELAY);
    const int64_t moved = s_moved, saved = s_moved_saved;
    xSemaphoreGive(s_time_lock);
    if (moved == saved || (moved != 0 && llabs(moved - saved) < 2)) return true;
    if (!setting_set_int(MOVED_KEY, (int)moved)) return false;
    s_moved_saved = moved;
    ESP_LOGI(TAG, "The network has moved the clock chip by %+lld s in all", (long long)moved);
    return true;
}

// The start-up task, and then the watch task: brings the radio up once, then
// every few seconds joins the best known network if there is no link, reads
// the signal strength (RSSI), starts SNTP once, and copies a new time into the
// clock chip.
static void net_task(void *arg)
{
    s_state = NET_STARTING;
    if (!radio_start()) {
        ESP_LOGE(TAG, "The ESP32-C6 did not start");
        s_state = NET_FAILED;
        vTaskDelete(NULL);
    }
    known_load();
    s_state = NET_IDLE;
    xEventGroupSetBits(s_events, BIT_READY);
    bool have_time = false;
    TickType_t asked = 0;
    for (;; vTaskDelay(pdMS_TO_TICKS(s_state == NET_UP ? 1000 : 5000))) {
        if (s_state == NET_IDLE && s_nknown && xSemaphoreTake(s_radio, 0)) { // at start, and after losing the network
            const int k = s_state == NET_IDLE ? best_known() : -1;
            if (k >= 0) {
                strlcpy(s_ssid, s_known[k].ssid, sizeof(s_ssid));
                s_reason = 0;
                if (join(s_known[k].ssid, s_known[k].pass)) {
                    ESP_LOGI(TAG, "Connected to \"%s\", address %s", s_ssid, s_ip);
                    for (int i = 0; i < s_nknown; i++) s_known[i].fails = 0;
                } else if (s_known[k].fails < 255) s_known[k].fails++;
            }
            xSemaphoreGive(s_radio);
        }
        wifi_ap_record_t ap;
        if (s_state == NET_UP && (!s_rssi || xTaskGetTickCount() - asked > pdMS_TO_TICKS(5000))) {
            asked = xTaskGetTickCount();
            if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) s_rssi = ap.rssi;
        }
        if (s_state == NET_UP && !have_time) {
            esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            have_time = esp_netif_sntp_init(&cfg) == ESP_OK; // it keeps asking in the background
        }
        if (s_new_time) {
            s_new_time = false;
            if (save_moved())
                board_clock_from_network();
            else
                ESP_LOGW(TAG, "The clock chip keeps its time: the move can't be saved");
        }
    }
}

// Called once by main.c. ESP_ERROR_CHECK() stops the app with a message and
// restarts the chip if a call fails: these only fail when something is badly
// wrong, and nothing would work without them.
void net_start(void)
{
    s_events = xEventGroupCreate();
    s_radio = xSemaphoreCreateMutex();
    s_time_lock = xSemaphoreCreateMutex();
    s_moved_before = s_moved = s_moved_saved = setting_get_int(MOVED_KEY, 0); // clock_rule.c limits it
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip, NULL));
    xTaskCreate(net_task, "net", 6144, NULL, 4, NULL);
}
