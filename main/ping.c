/*
 * `ping`, with ESP-IDF's esp_ping (it runs in its own task).
 *
 * shell.c calls ping_run() when you type `ping host`. In docs/how-it-works.md
 * this belongs to the console (shell.c, ping.c).
 *
 * esp_ping sends the pings from a FreeRTOS task of its own (a task is a thread:
 * FreeRTOS, the small operating system inside ESP-IDF, switches between them)
 * and tells us about each answer through callbacks that run in that task. The
 * callbacks only put a short message into a queue (a thread-safe mailbox of
 * fixed size), and ping_run() takes them out and prints them in the shell's
 * own task. That way only one task writes to the console.
 */
#include "ping.h"

#include <netdb.h>
#include <string.h>

#include "app.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "ping/ping_sock.h"

typedef struct { int kind; uint32_t ms; } reply_t; // kind: 1 answer, 0 timeout, -1 finished

// Runs in esp_ping's task. The 0 means: don't wait if the queue is full; a
// lost line is better than a stuck ping task.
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
    // Only the address is wanted, and a ping is no stream: no socket type, so
    // that nothing is asked for that doesn't fit.
    struct addrinfo hints = {.ai_family = AF_INET}, *res = NULL;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) {
        con_printf("%s: name not found\n", host);
        return;
    }
    esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
    cfg.count = 4;
    struct in_addr a = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
    inet_addr_to_ip4addr(ip_2_ip4(&cfg.target_addr), &a);
    IP_SET_TYPE_VAL(cfg.target_addr, IPADDR_TYPE_V4); // nothing to set when lwIP is built without IPv6
    freeaddrinfo(res);
    // Room for 8 messages; 4 answers and the end fit with room to spare.
    QueueHandle_t q = xQueueCreate(8, sizeof(reply_t));
    esp_ping_callbacks_t cb = {.cb_args = q, .on_ping_success = on_ok, .on_ping_timeout = on_timeout, .on_ping_end = on_end};
    esp_ping_handle_t h;
    if (q && esp_ping_new_session(&cfg, &cb, &h) == ESP_OK) {
        esp_ping_start(h);
        reply_t r = {0};
        // pdMS_TO_TICKS turns milliseconds into FreeRTOS ticks, its unit of time.
        // Ten seconds without any message means esp_ping has gone quiet: stop.
        while (xQueueReceive(q, &r, pdMS_TO_TICKS(10000)) && r.kind >= 0) {
            if (r.kind) con_printf("answer from " IPSTR " in %lu ms\n", IP2STR(ip_2_ip4(&cfg.target_addr)), (unsigned long)r.ms);
            else con_printf("no answer\n");
        }
        esp_ping_delete_session(h);
        vTaskDelay(pdMS_TO_TICKS(50)); // its task still refers to the queue for a moment
        // Gone quiet before the end: its task may still be in the middle of the pings and call
        // back later, into the queue. Better to leave the queue (a few bytes, and only then) than
        // to free it under that task.
        if (r.kind >= 0) q = NULL;
    }
    if (q) vQueueDelete(q);
}
