#include <FreeRTOS.h>
#include <task.h>

#include <libopencm3/cm3/scb.h>

#include "protect.h"
#include "adc.h"
#include "ble.h"
#include "board.h"
#include "buzzer.h"
#include "button.h"
#include "cells.h"
#include "soc.h"
#include "log.h"
#include "mosfet.h"
#include "shiftreg.h"
#include "syslog.h"
#include "update.h"

#define POLL_MS 20
/* Below the pressed threshold by this much counts as released */
#define HYSTERESIS_MV 200
/* Held this long: power off, while still held (the beep says let go; the
 * board goes off on release). The original: ~5 s */
#define POWEROFF_HOLD_MS 3000
/* Shorter presses, at least this long: powersave on / off */
#define SHORT_PRESS_MS 50

static volatile bool pressed;
/* Powered off, but still running: the debug probe powers the MCU */
static volatile bool off;


void power_off(uint8_t why)
{
	protect_shutdown();
	// A precharge or a protection pass already under way finishes first
	vTaskDelay(pdMS_TO_TICKS(20));
	mosfet_all_off();
	hw_lock();
	soc_save(true);
	if (why)
		syslog_event(why);
	syslog_save_clock(true);
	hw_unlock();
	log_printf("power off");
	buzzer_beep(100, 1000);
	vTaskDelay(pdMS_TO_TICKS(150));
	// Releases the power hold; stays on while the button is still held
	shiftreg_enable(false);
	off = true;
}


/* Powersave: the Bluetooth module off. One low beep on, two short ones
 * when Bluetooth is back */
static void toggle_powersave()
{
	bool save = ble_powered();
	ble_set_power(!save);
	log_printf("powersave %s", save ? "on" : "off");
	if( save ) {
		buzzer_beep(150, 1500);
	} else {
		buzzer_beep(60, 2700);
		vTaskDelay(pdMS_TO_TICKS(60));
		buzzer_beep(60, 2700);
	}
}


bool button_pressed()
{
	return pressed;
}


static void button_task(void *)
{
	TickType_t since = 0;
	// The press that powered the board on is still held at boot: only a
	// press that starts after a release counts
	bool armed = false;

	// This press already powered off: its release does nothing more
	bool fired = false;

	for( ;; ) {
		vTaskDelay(pdMS_TO_TICKS(POLL_MS));
		uint32_t mv = adc_read_mv(BUTTON_ADC_CHANNEL, 4);

		if( !armed ) {
			armed = mv < BUTTON_PRESSED_MV - HYSTERESIS_MV;
			continue;
		}

		if( !pressed && mv > BUTTON_PRESSED_MV ) {
			pressed = true;
			fired = false;
			since = xTaskGetTickCount();
			log_printf("button: pressed (%lu mV)", (unsigned long)mv);
			if( off ) {
				// Still running after power off (probe power): start over,
				// which latches the power hold again
				log_printf("button: pressed while off, reset");
				vTaskDelay(pdMS_TO_TICKS(50));
				boot_count_clear();
				scb_reset_system();
			}
		} else if( pressed && mv < BUTTON_PRESSED_MV - HYSTERESIS_MV ) {
			pressed = false;
			uint32_t ms = (xTaskGetTickCount() - since) * portTICK_PERIOD_MS;
			log_printf("button: released after %lu ms", (unsigned long)ms);
			if( !fired && ms >= SHORT_PRESS_MS )
				toggle_powersave();
		} else if( pressed && !fired
			   && (xTaskGetTickCount() - since) * portTICK_PERIOD_MS >= POWEROFF_HOLD_MS ) {
			fired = true;
			log_printf("button: held %u ms", POWEROFF_HOLD_MS);
			power_off(ev::POWEROFF_BUTTON);
		}
	}
}


void button_start()
{
	xTaskCreate(button_task, "button", 256, nullptr, 1, nullptr);
}
