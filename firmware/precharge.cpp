#include <FreeRTOS.h>
#include <task.h>

#include "console.h"
#include "log.h"
#include "mosfet.h"
#include "precharge.h"
#include "protect.h"

static TaskHandle_t task;
static volatile bool running, abort_req;
static volatile uint32_t want_ms, started_tick, pulses, trips;
static const char *volatile who_asked = "";


bool precharge_start(uint32_t ms, const char *who)
{
	if (running)
		return false;
	want_ms = ms;
	who_asked = who;
	abort_req = false;
	pulses = trips = 0;
	started_tick = xTaskGetTickCount();
	running = true;
	xTaskNotifyGive(task);
	return true;
}


void precharge_abort()
{
	if (running)
		abort_req = true;
}


bool precharge_running()
{
	return running;
}


void precharge_status()
{
	if (!running) {
		console_printf("Precharge idle (%s)\r\n", BOARD_PRECHARGE);
		return;
	}
	uint32_t ms = (xTaskGetTickCount() - started_tick) * portTICK_PERIOD_MS;
	console_printf("Precharge %lu.%lu of %lu s, %lu pulses, %lu comparator trips\r\n",
		(unsigned long)(ms / 1000), (unsigned long)(ms % 1000 / 100), (unsigned long)(want_ms / 1000),
		(unsigned long)pulses, (unsigned long)trips);
}


/* Stopped early: why, or nullptr to go on */
static const char *stop_reason()
{
	const char *why = nullptr;
	if (abort_req)
		return "aborted";
	if (!protect_discharge_allowed(&why))
		return why;
	return nullptr;
}


const char *precharge_pulses(uint32_t ms, uint32_t pulse_us, uint32_t gap_ms)
{
	uint32_t gap_ticks = pdMS_TO_TICKS(gap_ms);
	uint32_t run = 0;	// trips in a row
	TickType_t start = xTaskGetTickCount(), last = start;
	while (xTaskGetTickCount() - start < pdMS_TO_TICKS(ms)) {
		if (const char *why = stop_reason())
			return why;
		PulseResult r = mosfet_pulse(pulse_us);
		++pulses;
		if (r.trip) {
			++trips;
			++run;
		} else {
			run = 0;
		}
		if (mosfet_state().short_circuit) {
			protect_short_circuit();
			return "short circuit: the comparator stays low";
		}
		if (run >= PRECHARGE_PULSE_FAIL) {
			protect_short_circuit();
			return "short circuit or too heavy a load: every pulse trips the comparator";
		}
		if (gap_ticks)
			vTaskDelayUntil(&last, gap_ticks);
		else
			taskYIELD();
	}
	return nullptr;
}


const char *precharge_resistor(uint32_t ms)
{
	mosfet_precharge(true);
	const char *why = nullptr;
	TickType_t start = xTaskGetTickCount();
	while (!why && xTaskGetTickCount() - start < pdMS_TO_TICKS(ms)) {
		vTaskDelay(pdMS_TO_TICKS(10));
		why = stop_reason();
	}
	return why;
}


static void precharge_task(void *)
{
	for (;;) {
		ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
		uint32_t ms = want_ms;
		const char *why = nullptr;
		if (ms) {
			log_printf("precharge: %lu s (%s), for %s", (unsigned long)(ms / 1000), BOARD_PRECHARGE,
				who_asked);
			why = board_precharge(ms);
		}
		if (!why)
			why = stop_reason();
		if (!why)
			mosfet_discharge(true);
		mosfet_precharge(false);
		if (why)
			log_printf("precharge: discharge not on: %s (%lu pulses, %lu trips)", why,
				(unsigned long)pulses, (unsigned long)trips);
		else if (ms)
			log_printf("precharge: done, %lu pulses, %lu comparator trips: discharge on", (unsigned long)pulses,
				(unsigned long)trips);
		running = false;
	}
}


void precharge_init()
{
	// Over protection and Bluetooth (2): the gaps keep their timing; it
	// sleeps between pulses
	xTaskCreate(precharge_task, "prech", 192, nullptr, 3, &task);
}
