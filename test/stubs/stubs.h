/*
 * What a PC test can set and see of the ESP-IDF and FreeRTOS stand-ins in this
 * folder (stubs.c).
 *
 * The headers here (esp_log.h, freertos/task.h ...) let a file of main/ that
 * calls ESP-IDF build unchanged with the PC's gcc: add -Itest/stubs, link
 * stubs.c, and write fakes for the app's other files in the test. They declare
 * only what the files tested so far use; a new file adds what it needs. Time is
 * a number that only vTaskDelay() moves, so a test of a timeout takes no time
 * and gives the same result every run.
 */
#pragma once

#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

extern int64_t stub_now_us; // what esp_timer_get_time() returns

// Called by vTaskDelay() after it has moved the clock on: a test can stop a
// loop that waits for something that never comes (longjmp out of it).
extern void (*stub_on_delay)(TickType_t ticks);

// esp_restart() calls this, which must not return (longjmp). Without one it aborts.
extern void (*stub_on_restart)(void);

// vTaskDelete(NULL) calls this: a task that ends itself never returns from it,
// so this must not either (longjmp). Without one it aborts.
extern void (*stub_on_task_end)(void);

// The last task that xTaskCreate() was asked for. It is not started: the test
// runs it itself, if it wants to.
extern TaskFunction_t stub_task_fn;
extern const char *stub_task_name;
extern uint32_t stub_task_stack;
