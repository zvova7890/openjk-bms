#ifndef SIM_H
#define SIM_H

/*
 * Host tests: a deterministic stand-in for FreeRTOS. Every task the
 * firmware creates runs on its own thread, but only one runs at a time:
 * a blocking call (vTaskDelay, vTaskDelayUntil, ulTaskNotifyTake with its
 * timeout) hands over to the highest-priority task that is ready, and when
 * none is, the clock moves on 1 ms (calling vApplicationTickHook, as SysTick does).
 * xTaskNotifyGive to a higher-priority task switches to it at once.
 *
 * The test itself is the lowest-priority task: run_for() lets the
 * firmware run that long. Interrupts: the test calls the handler.
 */

#include <stdint.h>

namespace sim
{

extern uint32_t now_ms;
extern uint16_t gpio[4];	// GPIOA..GPIOD input / output levels

/* Once per test, before anything creates a task */
void init();

/* The firmware runs for ms (the test task sleeps) */
void run_for(uint32_t ms);

/* Runs until cond() holds, max_ms at most: false on timeout */
bool run_until(bool (*cond)(), uint32_t max_ms);

/* The calling task's id (0: the test) */
int current();

}

#endif
