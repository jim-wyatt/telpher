/*
 * The ESP-IDF and FreeRTOS functions that the headers in this folder declare,
 * done the simplest way that lets a PC test run the code that calls them.
 * stubs.h says what a test can set.
 */
#include "stubs.h"

#include <stdlib.h>

#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_private/esp_clk.h"
#include "esp_system.h"
#include "esp_timer.h"

int64_t stub_now_us;
void (*stub_on_delay)(TickType_t ticks);
void (*stub_on_restart)(void);
TaskFunction_t stub_task_fn;
const char *stub_task_name;
uint32_t stub_task_stack;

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
    stub_task_fn = fn;
    stub_task_name = name;
    stub_task_stack = stack;
    if (handle) *handle = NULL;
    return pdPASS;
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
