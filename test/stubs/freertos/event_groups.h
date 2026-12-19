// Stand-in for FreeRTOS's event_groups.h on the PC tests (see test/stubs/stubs.h).
// A wait that would block first lets stub_on_wait deliver what is pending (an
// event of ESP-IDF, say); only if nothing sets the bits does its time pass.
#pragma once

#include "esp_bit_defs.h"
#include "freertos/FreeRTOS.h"

typedef uint32_t EventBits_t;
typedef struct stub_event_group *EventGroupHandle_t;

EventGroupHandle_t xEventGroupCreate(void);
EventBits_t xEventGroupSetBits(EventGroupHandle_t group, EventBits_t bits);
EventBits_t xEventGroupClearBits(EventGroupHandle_t group, EventBits_t bits);
EventBits_t xEventGroupGetBits(EventGroupHandle_t group);
EventBits_t xEventGroupWaitBits(EventGroupHandle_t group, EventBits_t bits, BaseType_t clear,
                                BaseType_t all, TickType_t ticks);
