// Stand-in for FreeRTOS's FreeRTOS.h on the PC tests (see test/stubs/stubs.h).
// A tick is 1 ms, as on the Tab5 (CONFIG_FREERTOS_HZ=1000).
#pragma once

#include <stdint.h>

#include "sdkconfig.h" // as in ESP-IDF, where every header brings the CONFIG_ values along

typedef uint32_t TickType_t;
typedef int BaseType_t;
typedef unsigned UBaseType_t;
#define pdTRUE            1
#define pdFALSE           0
#define pdPASS            pdTRUE
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define portMAX_DELAY     ((TickType_t)0xffffffffu)

// A spinlock for short critical sections (taskENTER_CRITICAL() in task.h). One
// thread runs here, so it only counts: taking it twice would hang the Tab5.
typedef struct {
    int taken;
} portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED {0}
