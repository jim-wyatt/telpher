/* `ping`, with ESP-IDF's esp_ping (it runs in its own task). */
#include "ping.h"

#include <netdb.h>
#include <string.h>

#include "app.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "ping/ping_sock.h"

typedef struct { int kind; uint32_t ms; } reply_t; // kind: 1 answer, 0 timeout, -1 finished

static void report(esp_ping_handle_t h, void *q, int kind)
{
    reply_t r = {.kind = kind};
    if (kind == 1) esp_ping_get_profile(h, ESP_PING_PROF_TIMEGAP, &r.ms, sizeof(r.ms));
    xQueueSend((QueueHandle_t)q, &r, 0);
}
static void on_ok(esp_ping_handle_t h, void *q) { report(h, q, 1); }
static void on_timeout(esp_ping_handle_t h, void *q) { report(h, q, 0); }
static void on_end(esp_ping_handle_t h, void *q) { report(h, q, -1); }

void ping_run(const char *host)
{
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *res = NULL;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) {
        con_printf("%s: name not found\n", host);
        return;
    }
    esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
    cfg.count = 4;
    struct in_addr a = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
    inet_addr_to_ip4addr(ip_2_ip4(&cfg.target_addr), &a);
    cfg.target_addr.type = IPADDR_TYPE_V4;
    freeaddrinfo(res);
    QueueHandle_t q = xQueueCreate(8, sizeof(reply_t));
    esp_ping_callbacks_t cb = {.cb_args = q, .on_ping_success = on_ok, .on_ping_timeout = on_timeout, .on_ping_end = on_end};
    esp_ping_handle_t h;
    if (q && esp_ping_new_session(&cfg, &cb, &h) == ESP_OK) {
        esp_ping_start(h);
        reply_t r;
        while (xQueueReceive(q, &r, pdMS_TO_TICKS(10000)) && r.kind >= 0) {
            if (r.kind) con_printf("answer from " IPSTR " in %lu ms\n", IP2STR(ip_2_ip4(&cfg.target_addr)), (unsigned long)r.ms);
            else con_printf("no answer\n");
        }
        esp_ping_delete_session(h);
        vTaskDelay(pdMS_TO_TICKS(50)); // its task still refers to the queue for a moment
    }
    if (q) vQueueDelete(q);
}
