/*
 * The ESP-IDF and FreeRTOS functions that the headers in this folder declare,
 * done the simplest way that lets a PC test run the code that calls them.
 * stubs.h says what a test can set.
 */
#include "stubs.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "esp_chip_info.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_private/esp_clk.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/event_groups.h"

int64_t stub_now_us;
void (*stub_on_delay)(TickType_t ticks);
void (*stub_on_restart)(void);
void (*stub_on_task_end)(void);
bool stub_task_create_fails;
TaskFunction_t stub_task_fn;
const char *stub_task_name;
uint32_t stub_task_stack;
bool (*stub_on_wait)(void);
SemaphoreHandle_t stub_mutexes[STUB_MUTEXES];
int stub_nmutexes;
void (*stub_on_log)(const char *tag, const char *line);

void esp_log_stub(const char *tag, const char *fmt, ...)
{
    if (!stub_on_log) return;
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    stub_on_log(tag, line);
}

void stub_error_check_failed(esp_err_t code, const char *what)
{
    fprintf(stderr, "ESP_ERROR_CHECK failed: %s is %s\n", what, esp_err_to_name(code));
    abort();
}

int64_t esp_timer_get_time(void)
{
    return stub_now_us;
}

void vTaskDelay(TickType_t ticks)
{
    stub_now_us += (int64_t)ticks * 1000;
    if (stub_on_delay) stub_on_delay(ticks);
}

BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                       UBaseType_t priority, TaskHandle_t *handle)
{
    (void)arg;
    (void)priority;
    if (stub_task_create_fails) {
        stub_task_create_fails = false;
        return pdFALSE;
    }
    stub_task_fn = fn;
    stub_task_name = name;
    stub_task_stack = stack;
    if (handle) *handle = NULL;
    return pdPASS;
}

TickType_t xTaskGetTickCount(void)
{
    return (TickType_t)(stub_now_us / 1000);
}

void vTaskDelete(TaskHandle_t task)
{
    if (task == NULL && stub_on_task_end) stub_on_task_end();
    if (task == NULL) abort(); // a task that ends itself doesn't come back
}

void esp_restart(void)
{
    if (stub_on_restart) stub_on_restart();
    abort(); // a restart never comes back
}

const char *esp_get_idf_version(void)
{
    return "v6.1.1";
}

// The Tab5's ESP32-P4: revision 1.0, two cores at 360 MHz
void esp_chip_info(esp_chip_info_t *out)
{
    *out = (esp_chip_info_t){.revision = 100, .cores = 2};
}
int esp_clk_cpu_freq(void)
{
    return 360000000;
}

size_t heap_caps_get_free_size(uint32_t caps)
{
    return caps & MALLOC_CAP_SPIRAM ? 30u << 20 : 400u << 10;
}

const char *esp_err_to_name(esp_err_t code)
{
    switch (code) {
    case ESP_OK:                      return "ESP_OK";
    case ESP_FAIL:                    return "ESP_FAIL";
    case ESP_ERR_NO_MEM:              return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG:         return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE:       return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_INVALID_SIZE:        return "ESP_ERR_INVALID_SIZE";
    case ESP_ERR_NOT_FOUND:           return "ESP_ERR_NOT_FOUND";
    case ESP_ERR_INVALID_VERSION:     return "ESP_ERR_INVALID_VERSION";
    case ESP_ERR_OTA_VALIDATE_FAILED: return "ESP_ERR_OTA_VALIDATE_FAILED";
    default:                          return "UNKNOWN ERROR";
    }
}

/* ---- Event groups and mutexes ------------------------------------------------ */
struct stub_event_group {
    EventBits_t bits;
};

EventGroupHandle_t xEventGroupCreate(void)
{
    return calloc(1, sizeof(struct stub_event_group));
}
EventBits_t xEventGroupSetBits(EventGroupHandle_t g, EventBits_t bits)
{
    return g->bits |= bits;
}
EventBits_t xEventGroupClearBits(EventGroupHandle_t g, EventBits_t bits)
{
    const EventBits_t before = g->bits;
    g->bits &= ~bits;
    return before;
}
EventBits_t xEventGroupGetBits(EventGroupHandle_t g)
{
    return g->bits;
}

// As FreeRTOS: the bits as they were when the wait ended (before clearing).
EventBits_t xEventGroupWaitBits(EventGroupHandle_t g, EventBits_t bits, BaseType_t clear,
                                BaseType_t all, TickType_t ticks)
{
    for (;;) {
        const EventBits_t now = g->bits, have = now & bits;
        if (all ? have == bits : have != 0) {
            if (clear) g->bits &= ~bits;
            return now;
        }
        if (stub_on_wait && stub_on_wait()) continue;
        if (ticks == portMAX_DELAY) {
            fprintf(stderr, "xEventGroupWaitBits: waits for ever for bits nothing sets\n");
            abort();
        }
        stub_now_us += (int64_t)ticks * 1000;
        return g->bits;
    }
}

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    SemaphoreHandle_t m = calloc(1, sizeof(*m));
    if (stub_nmutexes < STUB_MUTEXES) stub_mutexes[stub_nmutexes++] = m;
    return m;
}
BaseType_t xSemaphoreTake(SemaphoreHandle_t m, TickType_t ticks)
{
    if (!m->held) {
        m->held = 1;
        m->takes++;
        return pdTRUE;
    }
    if (ticks == 0) return pdFALSE;
    // Only another task could give it back, and there is none: on the Tab5
    // this would hang (or, if this task holds it already, hang for ever).
    fprintf(stderr, "xSemaphoreTake: waits for a mutex that is held\n");
    abort();
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t m)
{
    if (!m->held) {
        fprintf(stderr, "xSemaphoreGive: the mutex was not taken\n");
        abort();
    }
    m->held = 0;
    return pdTRUE;
}
