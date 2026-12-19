// Stand-in for FreeRTOS's queue.h on the PC tests (see test/stubs/stubs.h).
// As in FreeRTOS, a queue is a ring of fixed-size slots, and taking an item or
// resetting the queue only moves its read and write positions: what was in a
// slot stays there until a later item is written over it. That is why
// keyboard.c fills its queues with blanks to forget a passphrase, and why a
// test can look at the slots themselves (storage) to see that it worked.
#pragma once

#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h" // as FreeRTOS's own queue.h does

typedef struct stub_queue {
    unsigned length, item_size; // slots, and bytes in each
    unsigned read, count;       // the slot read next, and how many items wait
    uint8_t *storage;           // length * item_size bytes
    int sends, dropped;         // items put in, and items refused because it was full
} *QueueHandle_t;

// NULL if stub_queue_create_fails
QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t item_size);
// Full: with ticks 0, refused at once. Only another task could make room, and
// there is none, so a wait is not modelled: the stub stops the test.
BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t ticks);
// Empty: first stub_on_wait may deliver (as another task would); if nothing
// comes, the ticks pass and it returns pdFALSE. A wait for ever stops the test.
BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t ticks);
BaseType_t xQueueReset(QueueHandle_t q); // empty again; the slots keep what they held
UBaseType_t uxQueueSpacesAvailable(QueueHandle_t q);
UBaseType_t uxQueueMessagesWaiting(QueueHandle_t q);
void vQueueDelete(QueueHandle_t q);
