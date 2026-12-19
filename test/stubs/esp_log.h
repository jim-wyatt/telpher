// Stand-in for ESP-IDF's esp_log.h on the PC tests (see test/stubs/stubs.h).
// Prints nothing, but hands each line to stub_on_log if a test set it (to check
// that no secret is ever logged), and the compiler still checks the arguments
// against the format.
#pragma once

extern void (*stub_on_log)(const char *tag, const char *line);
void __attribute__((format(printf, 2, 3))) esp_log_stub(const char *tag, const char *fmt, ...);
#define ESP_LOGE(tag, ...) esp_log_stub(tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) esp_log_stub(tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) esp_log_stub(tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) esp_log_stub(tag, __VA_ARGS__)

typedef enum {
    ESP_LOG_NONE,
    ESP_LOG_ERROR,
    ESP_LOG_WARN,
    ESP_LOG_INFO,
    ESP_LOG_DEBUG,
    ESP_LOG_VERBOSE
} esp_log_level_t;
void esp_log_level_set(const char *tag, esp_log_level_t level); // does nothing
