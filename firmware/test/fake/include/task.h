/* Host tests: the FreeRTOS task calls the firmware uses, on the
 * simulated scheduler (test/sim.cpp) */
#ifndef FAKE_TASK_H
#define FAKE_TASK_H

#include "FreeRTOS.h"

BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio,
	TaskHandle_t *handle);
TickType_t xTaskGetTickCount();
TickType_t xTaskGetTickCountFromISR();
void vTaskDelay(TickType_t ticks);
void vTaskDelayUntil(TickType_t *last, TickType_t increment);
BaseType_t xTaskNotifyGive(TaskHandle_t task);
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t wait);
void sim_yield();

#define taskYIELD()          sim_yield()
#define taskENTER_CRITICAL() do {} while (0)
#define taskEXIT_CRITICAL()  do {} while (0)

#endif
