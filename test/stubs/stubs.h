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

#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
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
// true: the next xTaskCreate() fails (no memory for the task), and remembers nothing.
extern bool stub_task_create_fails;
extern TaskFunction_t stub_task_fn;
extern const char *stub_task_name;
extern uint32_t stub_task_stack;
// Every task asked for so far, in order (keyboard.c starts two at once).
#define STUB_TASKS 8
extern struct stub_task {
    TaskFunction_t fn;
    const char *name;
    uint32_t stack;
    UBaseType_t priority;
    int core; // xTaskCreatePinnedToCore()'s; -1: any
} stub_tasks[STUB_TASKS];
extern int stub_ntasks;

// Called when xEventGroupWaitBits() or xQueueReceive() would block: return
// true if something happened meanwhile (the test delivered an event, or put an
// item into the queue), and the wait looks again. false: nothing will come, the
// wait times out (its ticks pass).
extern bool (*stub_on_wait)(void);

// Called by xQueueSend() first, before it looks at the queue: a test can run
// another task's step there, as the other core could between a sender's choice
// of queue and its send. It is called for the sends it makes itself too.
extern void (*stub_on_send)(QueueHandle_t q, const void *item);

// Every queue made so far, in order; one that vQueueDelete() freed is NULL here. true: the next xQueueCreate() fails (no memory).
#define STUB_QUEUES 8
extern QueueHandle_t stub_queues[STUB_QUEUES];
extern int stub_nqueues;
extern bool stub_queue_create_fails;

// Every mutex made so far, in order: a test can hold one as another task would
// (held = 1), or check that each was given back.
#define STUB_MUTEXES 8
extern SemaphoreHandle_t stub_mutexes[STUB_MUTEXES];
extern int stub_nmutexes;

// true: the next heap_caps_calloc() fails (no memory), and only that one.
extern bool stub_heap_fails;

// How often a critical section was entered (taskENTER_CRITICAL), and how many
// are open now: 0 whenever a test looks, or one was not left.
extern int stub_critical_entries, stub_critical_open;
