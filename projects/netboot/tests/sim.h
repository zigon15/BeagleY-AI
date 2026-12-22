/* Host equivalents of the five FreeRTOS queue/notification operations
 * used by the workers. No network, flash device or scheduler required. */
#pragma once
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    void **entries;
    unsigned head, used, size;
} StaticQueue_t, *QueueHandle_t;
typedef unsigned *TaskHandle_t;
typedef int BaseType_t;
#define pdPASS 1
#define pdTRUE 1
#define portMAX_DELAY UINT32_MAX
#define configASSERT assert
void enterCritical(void);
void exitCritical(void);
#define taskENTER_CRITICAL enterCritical
#define taskEXIT_CRITICAL exitCritical
TaskHandle_t xTaskGetCurrentTaskHandle(void);
void xTaskNotifyGive(TaskHandle_t task);
void ulTaskNotifyTake(int clear, unsigned timeout);
QueueHandle_t xQueueCreateStatic(unsigned size, unsigned item, uint8_t *buffer, StaticQueue_t *q);
int xQueueSend(QueueHandle_t q, const void *item, unsigned timeout);
int xQueueReceive(QueueHandle_t q, void *item, unsigned timeout);
unsigned uxQueueMessagesWaiting(QueueHandle_t q);
