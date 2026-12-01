/* SiteSentry fork, host tests only (us-v4.3.1-8): the FreeRTOS calls CamThink's MQTT client
 * (ms_mqtt_client.c, mqtt_outbox.c) and its TLS layer (ms_network.c) make, on pthreads, so that
 * code runs unchanged on the build computer (test/wake_e2e.c). One tick is one millisecond, as on
 * the camera (configTICK_RATE_HZ 1000). */
#ifndef SS_WAKE_SHIM_FREERTOS_H
#define SS_WAKE_SHIM_FREERTOS_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef uint32_t TickType_t;
typedef long BaseType_t;
typedef unsigned long UBaseType_t;
typedef uint32_t EventBits_t;
typedef uint32_t StackType_t;
typedef void (*TaskFunction_t)(void *);
typedef struct shim_sem *SemaphoreHandle_t;
typedef struct shim_group *EventGroupHandle_t;
typedef struct shim_task *TaskHandle_t;

#define pdTRUE   1
#define pdFALSE  0
#define pdPASS   1
#define portMAX_DELAY 0xffffffffu
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define pdTICKS_TO_MS(t)  ((uint32_t)(t))
#define configSTACK_DEPTH_TYPE uint16_t

TickType_t xTaskGetTickCount(void);
BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, configSTACK_DEPTH_TYPE depth, void *arg,
                       UBaseType_t prio, TaskHandle_t *out);
void vTaskDelete(TaskHandle_t t);
void vTaskDelay(TickType_t ticks);
int osDelay(uint32_t ticks);

SemaphoreHandle_t xSemaphoreCreateMutex(void);
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t ticks);
BaseType_t xSemaphoreGive(SemaphoreHandle_t s);
void vSemaphoreDelete(SemaphoreHandle_t s);

EventGroupHandle_t xEventGroupCreate(void);
EventBits_t xEventGroupSetBits(EventGroupHandle_t g, EventBits_t bits);
EventBits_t xEventGroupClearBits(EventGroupHandle_t g, EventBits_t bits);
EventBits_t xEventGroupWaitBits(EventGroupHandle_t g, EventBits_t bits, BaseType_t clear, BaseType_t all, TickType_t ticks);
void vEventGroupDelete(EventGroupHandle_t g);

/* the camera's hardware RNG (ms_network.c) */
typedef struct { int unused; } RNG_HandleTypeDef;
#define HAL_OK 0
int HAL_RNG_GenerateRandomNumber(RNG_HandleTypeDef *h, uint32_t *out);
#endif
