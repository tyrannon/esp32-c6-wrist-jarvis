#pragma once
typedef struct sim_task *TaskHandle_t;
void vTaskDelay(TickType_t t);
uint32_t ulTaskNotifyTake(int clear, TickType_t t);
void xTaskNotifyGive(TaskHandle_t t);
int xTaskCreate(void (*fn)(void *), const char *name, unsigned stack, void *arg, unsigned prio, TaskHandle_t *out);
