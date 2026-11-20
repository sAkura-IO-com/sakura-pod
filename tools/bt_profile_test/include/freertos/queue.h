#pragma once
#include "freertos/FreeRTOS.h"
typedef struct {
    uint8_t *storage;
    unsigned length, item_size, head, count;
} StaticQueue_t;
typedef StaticQueue_t *QueueHandle_t;
QueueHandle_t xQueueCreateStatic(unsigned length, unsigned item_size,
                                 uint8_t *storage, StaticQueue_t *tcb);
int xQueueSend(QueueHandle_t q, const void *item, TickType_t ticks);
int xQueueReceive(QueueHandle_t q, void *out, TickType_t ticks);
void xQueueReset(QueueHandle_t q);