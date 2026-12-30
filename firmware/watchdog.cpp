#include <libopencm3/stm32/dbgmcu.h>
#include <libopencm3/stm32/iwdg.h>

#include <FreeRTOS.h>
#include <task.h>

#include "console.h"
#include "log.h"
#include "watchdog.h"

static bool started;


void watchdog_feed()
{
	// The bootloader's may run already; harmless when it doesn't
	iwdg_reset();
	if (started)
		return;
	if (xTaskGetTickCount() < pdMS_TO_TICKS(WATCHDOG_START_S * 1000))
		return;
	boot_count_clear();
	// Not while a probe holds the core (flashing, a breakpoint)
	DBGMCU_CR |= DBGMCU_CR_IWDG_STOP;
	iwdg_set_period_ms(WATCHDOG_MS);
	iwdg_start();
	iwdg_reset();
	started = true;
	log_printf("watchdog: on, %d s", WATCHDOG_MS / 1000);
}


void watchdog_status()
{
	if (started)
		console_printf("Watchdog on, %d s, fed by protection\r\n", WATCHDOG_MS / 1000);
	else
		console_printf("Watchdog off, starts at %d s up\r\n", WATCHDOG_START_S);
}
