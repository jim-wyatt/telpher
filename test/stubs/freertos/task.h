// Stand-in for FreeRTOS's task.h on the PC tests (see test/stubs/stubs.h).
#pragma once

#include <stdint.h>

#include "freertos/FreeRTOS.h"

typedef void *TaskHandle_t;
typedef void (*TaskFunction_t)(void *arg);

void vTaskDelay(TickType_t ticks); // moves stub_now_us on; returns at once
BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                       UBaseType_t priority,
                       TaskHandle_t *handle); // remembers the task, doesn't run it
void vTaskDelete(TaskHandle_t task);          // NULL: the calling task. Calls stub_on_task_end
TickType_t xTaskGetTickCount(void);           // stub_now_us in ticks
