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

// Only voice.c uses these three; the test fakes them (voice_unit.c).
BaseType_t xTaskCreateWithCaps(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                               UBaseType_t priority, TaskHandle_t *handle, uint32_t caps);
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks);
BaseType_t xTaskNotifyGive(TaskHandle_t task);
// Also on core core (0 or 1); remembered as xTaskCreate() does.
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                                   UBaseType_t priority, TaskHandle_t *handle, BaseType_t core);
// Moves the clock to *previous + ticks (at least to now), sets *previous to that
// and calls stub_on_delay, as vTaskDelay() does.
BaseType_t xTaskDelayUntil(TickType_t *previous, TickType_t ticks);

// The task list, for board_log_stacks(). The test fakes both functions.
typedef uint8_t StackType_t; // ESP-IDF counts stacks in bytes
typedef struct {
    TaskHandle_t xHandle;
    const char *pcTaskName;
    UBaseType_t xTaskNumber;
    uint32_t usStackHighWaterMark; // the least free stack the task ever had, in StackType_t
} TaskStatus_t;
UBaseType_t uxTaskGetNumberOfTasks(void);
UBaseType_t uxTaskGetSystemState(TaskStatus_t *tasks, UBaseType_t size, uint32_t *total_run_time);

// stubs.c checks that a critical section is never entered twice and always left.
void stub_critical(portMUX_TYPE *mux, int step);
#define taskENTER_CRITICAL(mux) stub_critical((mux), 1)
#define taskEXIT_CRITICAL(mux)  stub_critical((mux), -1)
