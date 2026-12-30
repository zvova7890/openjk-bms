#include <stdio.h>
#include <string.h>

#include <FreeRTOS.h>
#include <task.h>

#include "aux.h"
#include "balance.h"
#include "ble_uart.h"
#include "button.h"
#include "calib.h"
#include "cells.h"
#include "console.h"
#include "mosfet.h"
#include "precharge.h"
#include "protect.h"
#include "settings.h"
#include "sleep.h"
#include "soc.h"
#include "status.h"
#include "watchdog.h"

#define ADC_CH_BALANCE 6	/* PA6 */

static const char *const ntc_name[AUX_NTC] = { "T1", "T2", "T3", "T4", "MOS" };


static const char *on_off(bool on)
{
	return on ? "ON" : "off";
}


void status_command(int, char **)
{
	// Cells: the pack's (setting 27; "cells" reads every tap)
	int cells = (int)setting::read(setting::CELL_COUNT);
	uint32_t mv[BOARD_CELLS];
	bool was = cells_begin();
	for (int n = 0; n < cells; ++n)
		mv[n] = cell_read_mv(n);
	int balance = (int)(cells_adc_filtered(ADC_CH_BALANCE) * 3000 / 4096);
	cells_end(was);

	int lo = 0, hi = 0;
	uint32_t sum = 0;
	for (int n = 0; n < cells; ++n) {
		sum += mv[n];
		if( mv[n] < mv[lo] ) lo = n;
		if( mv[n] > mv[hi] ) hi = n;
	}

	TickType_t t = xTaskGetTickCount() / configTICK_RATE_HZ;
	console_printf("== JK BMS  up %lu d %02lu:%02lu:%02lu  heap %u free\r\n",
		(unsigned long)(t / 86400), (unsigned long)(t / 3600 % 24),
		(unsigned long)(t / 60 % 60), (unsigned long)(t % 60),
		(unsigned)xPortGetFreeHeapSize());

	console_printf("Pack     %lu.%03lu V  avg %lu mV  delta %lu mV\r\n",
		(unsigned long)(sum / 1000), (unsigned long)(sum % 1000),
		(unsigned long)(sum / (uint32_t)cells), (unsigned long)(mv[hi] - mv[lo]));
	for (int row = 0; row < cells; row += 4) {
		console_printf("        ");
		for (int n = row; n < row + 4 && n < cells; ++n)
			console_printf(" %d: %4lu%c", n + 1, (unsigned long)mv[n],
				n == hi ? '^' : n == lo ? 'v' : ' ');
		console_printf("\r\n");
	}
	console_printf("         ^ max cell %d, v min cell %d\r\n", hi + 1, lo + 1);

	uint32_t uv = (uint32_t)(calib_vref() * 1000000.0f + 0.5f);
	console_printf("Calib    vref %lu.%06lu V (%s)\r\n",
		(unsigned long)(uv / 1000000), (unsigned long)(uv % 1000000), calib_source());

	uint8_t pct;
	uint32_t rem, cap;
	if( soc_get(pct, rem, cap) ) {
		console_printf("SOC      %u %%  %lu of %lu mAh (%s)\r\n", pct, (unsigned long)rem,
			(unsigned long)cap, soc_source());
		// Charging: up to the limit's upper value, past it to full
		uint8_t lim_pct;
		uint16_t lim_mv;
		protect_charge_limit(lim_pct, lim_mv);
		uint8_t to = lim_pct && cap && (uint64_t)rem * 100 / cap < lim_pct ? lim_pct : 100;
		int32_t ma;
		uint32_t min;
		if (soc_eta(to, ma, min)) {
			uint32_t a = (uint32_t)(ma < 0 ? -ma : ma);
			char what[24];
			if (ma < 0)
				snprintf(what, sizeof what, "empty");
			else if (to < 100)
				snprintf(what, sizeof what, "%u %%", to);
			else
				snprintf(what, sizeof what, "full");
			char note[48] = "";
			if (ma > 0 && lim_pct && to == 100)
				snprintf(note, sizeof note, " (past the %u %% charge limit)", lim_pct);
			else if (ma > 0 && lim_mv)
				snprintf(note, sizeof note, " (the charge limit: %u mV, not timed)", lim_mv);
			console_printf("         %s in %lu h %02lu min at %lu.%02lu A%s\r\n", what,
				(unsigned long)(min / 60), (unsigned long)(min % 60), (unsigned long)(a / 1000),
				(unsigned long)(a % 1000 / 10), note);
		}
	} else
		console_printf("SOC      -- (%s)\r\n", soc_source());
	uint32_t cycles, cycle_mah;
	soc_cycles(cycles, cycle_mah);
	console_printf("Cycles   %lu  (%lu mAh discharged in all)\r\n", (unsigned long)cycles,
		(unsigned long)cycle_mah);

	MosState m = mosfet_state();
	console_printf("MOSFETs  charge %s  discharge %s  precharge %s  heater %s\r\n",
		on_off(m.charge), on_off(m.discharge), on_off(m.precharge), on_off(m.heater));
	if (precharge_running())
		precharge_status();
	console_printf("Compar.  short circuit %s  charge overcurrent %s\r\n",
		m.short_circuit ? "TRIPPED" : "ok", m.charge_overcurrent ? "TRIPPED" : "ok");
	uint32_t waits, wait_us;
	protect_comparator_waits(waits, wait_us);
	console_printf("         interrupt waits %lu, longest %lu us\r\n", (unsigned long)waits,
		(unsigned long)wait_us);
	BleUartErrors ue;
	ble_uart_errors(ue);
	console_printf("BT UART  overrun %lu, framing %lu, noise %lu, buffer full %lu\r\n",
		(unsigned long)ue.overrun, (unsigned long)ue.framing, (unsigned long)ue.noise,
		(unsigned long)ue.full);

	protect_status();
	balance_status();
	if( !balance_running() )
		console_printf("         PA6 %d mV (PWMs off)\r\n", balance);

	AuxCurrent cur;
	if( aux_current(cur) )
		console_printf("Current  %ld mA (raw charge %u, discharge %u)\r\n",
			(long)cur.ma, cur.charge_raw, cur.discharge_raw);
	else
		console_printf("Current  no frame from the aux chip (PB2) in 3 s\r\n");

	int16_t temp[AUX_NTC];
	if( aux_temps(temp) ) {
		console_printf("Temps   ");
		for( int k = 0; k < AUX_NTC; ++k ) {
			if( k >= BATTERY_NTC && k != AUX_NTC_MOS )
				continue;
			if( temp[k] == AUX_NO_SENSOR ) {
				console_printf(" %s --", ntc_name[k]);
				continue;
			}
			int d = temp[k];
			console_printf(" %s %s%d.%d C", ntc_name[k], d < 0 ? "-" : "",
				(d < 0 ? -d : d) / 10, (d < 0 ? -d : d) % 10);
		}
		console_printf("\r\n");
	} else {
		console_printf("Temps    no frame from the aux chip (PB2) in 3 s\r\n");
	}

	console_printf("Button   %s\r\n", button_pressed() ? "pressed" : "released");
	watchdog_status();
	sleep_status();
}
