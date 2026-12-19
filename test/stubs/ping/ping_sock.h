// Stand-in for ESP-IDF's ping/ping_sock.h on the PC tests (see
// test/stubs/stubs.h): esp_ping, which pings from a task of its own and calls
// back for each answer. The types and the default configuration are ESP-IDF's;
// the test fakes the functions (and, with them, the network).
#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "lwip/inet.h"
#include "lwip/ip_addr.h"

typedef void *esp_ping_handle_t;
typedef struct {
    void *cb_args;
    void (*on_ping_success)(esp_ping_handle_t hdl, void *args);
    void (*on_ping_timeout)(esp_ping_handle_t hdl, void *args);
    void (*on_ping_end)(esp_ping_handle_t hdl, void *args);
} esp_ping_callbacks_t;
typedef struct {
    uint32_t count, interval_ms, timeout_ms, data_size;
    int tos, ttl;
    ip_addr_t target_addr;
    uint32_t task_stack_size, task_prio, interface;
} esp_ping_config_t;
// target_addr: lwIP's IP_ANY_TYPE, 0.0.0.0; the stack size is ESP_TASK_PING_STACK's
#define ESP_PING_DEFAULT_CONFIG()   \
    {.count = 5,                    \
     .interval_ms = 1000,           \
     .timeout_ms = 1000,            \
     .data_size = 64,               \
     .tos = 0,                      \
     .ttl = 64,                     \
     .target_addr = {0},            \
     .task_stack_size = 2048 + 512, \
     .task_prio = 2,                \
     .interface = 0}
typedef enum {
    ESP_PING_PROF_SEQNO,
    ESP_PING_PROF_TOS,
    ESP_PING_PROF_TTL,
    ESP_PING_PROF_REQUEST,
    ESP_PING_PROF_REPLY,
    ESP_PING_PROF_IPADDR,
    ESP_PING_PROF_SIZE,
    ESP_PING_PROF_TIMEGAP,
    ESP_PING_PROF_DURATION
} esp_ping_profile_t;

esp_err_t esp_ping_new_session(const esp_ping_config_t *config, const esp_ping_callbacks_t *cbs,
                               esp_ping_handle_t *hdl_out);
esp_err_t esp_ping_delete_session(esp_ping_handle_t hdl);
esp_err_t esp_ping_start(esp_ping_handle_t hdl);
esp_err_t esp_ping_get_profile(esp_ping_handle_t hdl, esp_ping_profile_t profile, void *data,
                               uint32_t size);
