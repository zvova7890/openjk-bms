#include <stdint.h>

#include <FreeRTOS.h>
#include <task.h>
#include <libopencm3/cm3/cortex.h>
#include <libopencm3/cm3/scb.h>
#include <libopencm3/cm3/systick.h>

#include "console.h"
#include "sleep.h"

#if CPU_SLEEP

/* Time asleep, SysTick counts (STK_RVR + 1 a tick) */
static volatile uint64_t slept;


/* Interrupts off around the WFI: it still wakes on one pending, which then
 * runs after cm_enable_interrupts(), and the SysTick value read on waking
 * is from before the tick handler. At most one tick asleep: the tick wakes
 * it, so one wrap of the counter at most */
extern "C" void vApplicationIdleHook()
{
	cm_disable_interrupts();
	if (!(SCB_ICSR & SCB_ICSR_PENDSTSET)) {
		uint32_t v0 = STK_CVR;
		__asm volatile("dsb\n\twfi\n\tisb" ::: "memory");
		uint32_t v1 = STK_CVR;
		bool wrapped = (SCB_ICSR & SCB_ICSR_PENDSTSET) || v1 > v0;
		slept += wrapped ? v0 + STK_RVR + 1 - v1 : v0 - v1;
	}
	cm_enable_interrupts();
}


void sleep_status()
{
	static uint64_t last_slept;
	static TickType_t last_at;
	taskENTER_CRITICAL();
	uint64_t s = slept;
	taskEXIT_CRITICAL();
	TickType_t now = xTaskGetTickCount();
	uint64_t span = (uint64_t)(now - last_at) * (STK_RVR + 1);
	uint32_t pct10 = span ? (uint32_t)((s - last_slept) * 1000 / span) : 0;
	console_printf("CPU      sleep on: asleep %lu.%lu %% of the last %lu s\r\n",
		(unsigned long)(pct10 / 10), (unsigned long)(pct10 % 10),
		(unsigned long)((now - last_at) / configTICK_RATE_HZ));
	last_slept = s;
	last_at = now;
}

#else

void sleep_status()
{
	console_printf("CPU      sleep off (build with make SLEEP=1)\r\n");
}

#endif
