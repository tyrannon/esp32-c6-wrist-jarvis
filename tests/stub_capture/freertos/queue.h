#pragma once
typedef struct sim_queue *QueueHandle_t;
QueueHandle_t xQueueCreate(unsigned n, unsigned size);
int xQueueSend(QueueHandle_t q, const void *item, TickType_t t);
int xQueueReceive(QueueHandle_t q, void *item, TickType_t t);
