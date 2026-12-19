// Stand-in for FreeRTOS's semphr.h on the PC tests (see test/stubs/stubs.h).
// Mutexes only. A test runs in one thread, so taking one that is held can only
// succeed with no wait: with a wait it would hang for ever, and the stub stops
// the test instead. stub_mutexes lets a test hold one as another task would.
#pragma once

#include "freertos/FreeRTOS.h"

typedef struct stub_mutex {
    int held;  // 1: taken
    int takes; // how often it was taken
} *SemaphoreHandle_t;

SemaphoreHandle_t xSemaphoreCreateMutex(void);
BaseType_t xSemaphoreTake(SemaphoreHandle_t m, TickType_t ticks);
BaseType_t xSemaphoreGive(SemaphoreHandle_t m);
