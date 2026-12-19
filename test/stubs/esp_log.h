// Stand-in for ESP-IDF's esp_log.h on the PC tests (see test/stubs/stubs.h).
// Prints nothing, but the compiler still checks the arguments against the format.
#pragma once

static inline void __attribute__((format(printf, 2, 3))) esp_log_stub(const char *tag,
                                                                      const char *fmt, ...)
{
    (void)tag;
    (void)fmt;
}
#define ESP_LOGE(tag, ...) esp_log_stub(tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) esp_log_stub(tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) esp_log_stub(tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) esp_log_stub(tag, __VA_ARGS__)
