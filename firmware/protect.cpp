#include <stdlib.h>
#include <string.h>

#include <FreeRTOS.h>
#include <task.h>

#include <libopencm3/cm3/dwt.h>
#include <libopencm3/cm3/nvic.h>
#include <libopencm3/stm32/exti.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>

#include "aux.h"
#include "balance.h"
#include "board.h"
#include "button.h"
#include "calib.h"
#include "soc.h"
#include "cells.h"
#include "console.h"
#include "eeprom.h"
#include "log.h"
#include "mosfet.h"
#include "precharge.h"
#include "resetinfo.h"
#include "protect.h"
#include "settings.h"
#include "watchdog.h"
#include "syslog.h"

#define PERIOD_MS     500
#define SETTINGS_MS   10000	// settings read again this often
/* Discharge on while charging though discharge is blocked, and charge on
 * while discharging though charge is blocked (the original's MosCtrlD /
 * MosCtrlC, FUN_0800a65e / FUN_0800ad14: over 1 A): the current then
 * flows through the MOSFETs, not their body diodes. Off again under
 * ASSIST_OFF_MA (the original has no hysteresis). Here from 0.5 A:
 * at the original's 1 A, a light load ran on a body diode (~0.6 V) */
#define ASSIST_ON_MA  500
#define ASSIST_OFF_MA 250
#define CELL_VALID_MIN 600	// as the original's sample_cells
#define CELL_VALID_MAX 4800
#define OV_UV_READS   2		// consecutive readings before OVP/UVP trips
/* Power-off voltage (setting 10), as the original's FUN_0800b6c0: the
 * lowest cell at or under it this long, with the pack current within
 * POWEROFF_MAX_MA (charging stops it), and the board switches itself off */
#define POWEROFF_S      60
#define POWEROFF_MAX_MA 1000
/* Smart sleep, as the original's FUN_0800954e (once a second): while the
 * app's "Smart Sleep" switch (switch word bit 6) is on, the pack current
 * under SLEEP_MAX_MA and the lowest cell at or under the smart sleep
 * voltage (setting 0), a countdown from the smart sleep time (hours) runs;
 * anything else starts it over. At 0 the original logs and saves, and
 * powers off ~21 s later (SLEEP_GRACE_S). The original: up to 500 mA;
 * here: what the board can't read, BOARD_CURRENT_MIN_MA (board.h) */
#define SWITCH_WORD     0x115	// EEPROM, u16 (jk_write.cpp)
#define SLEEP_HOURS     0x119	// EEPROM, u8, 1..100
#define SWITCH_SLEEP    (1u << 6)
/* The app's "Disable Temp. Sensor": the battery sensors are left out, as
 * if not fitted (the original's FUN_08014122; it drops the MOS sensor too,
 * this firmware keeps it) */
#define SWITCH_NO_TEMP  (1u << 1)
#define SLEEP_MAX_MA    BOARD_CURRENT_MIN_MA
#define SLEEP_GRACE_S   21
/* Not in the original: charge limit with hysteresis, on the SOC or
 * on the highest cell (one of the two). It works the charge switch (setting
 * CHG_ON, as the app's):
 *  - the lower reached, the switch off: on (once each time it's reached;
 *    switched off by hand under it, it stays off)
 *  - the upper reached: off, when charging was switched on under the upper
 *    (by the lower, or by hand between or under the lower: up to the upper)
 *  - switched on by hand at or over the upper: charges on, to full; the
 *    upper acts again after the next switch on under it, or the lower.
 * A cell relaxing under the upper after charge off isn't a switch on, so
 * rising again doesn't count. At start the limits reached already don't
 * act (the saved switch stands: on over the upper, to full); a limit just
 * set acts at once.
 * EEPROM, SOC: 0x5a, upper %, lower %, sum of the two; upper 0 = off.
 * mV: 0x5a, u16 upper, u16 lower, sum of the 4 bytes; upper 0 = off.
 * The mV limit holds after LIMIT_HOLD_S at or over the upper (not on one
 * spike) and lets go after LIMIT_RELEASE_S at or under the lower (not on
 * the sag of a load) */
#define EE_CHG_LIMIT    0x3c0
#define EE_CHG_LIMIT_MV 0x3d0
#define LIMIT_HOLD_S    5
#define LIMIT_RELEASE_S 30

/* Comparator ISRs: no FreeRTOS calls, above configMAX_SYSCALL_INTERRUPT_PRIORITY
 * (critical sections don't hold them off). Under the aux receiver's (3):
 * the trip filter below busy-waits up to 1 ms in them, which mustn't hold
 * off its bit sampling */
#define IRQ_PRIORITY (4 << 4)
/* Hardware trips, as the original (FUN_0800a788 / FUN_0800ae34 filter,
 * FUN_0800a4ba / FUN_0800ab96 the rest):
 * - Filter: the line must stay low for the SCP delay (setting 32, us; the
 *   charge comparator half of it). The part under 1 ms is waited out in
 *   the ISR (two high reads in a row: a glitch), whole ms in the tick hook
 *   (a high read: a glitch). Then the MOSFET goes off
 * - Recovery: after the SCP recovery time (setting 17), both, and the line
 *   high again (the original only waits)
 * - Short circuit only: one within SCP_REPEAT_MS of the last recovery is a
 *   repeat; at SCP_REPEATS of them the discharge switch (setting 29) goes
 *   off, saved, and "SCP release failed" (system alarm bit 24) stays until
 *   the switch is turned on again */
#define SCP_REPEAT_MS    500
#define SCP_REPEATS      4

enum Fault
{
	F_OVP, F_UVP, F_CHG_OC, F_DSG_OC, F_CHG_OC_HW, F_SCP,
	F_CHG_OT, F_CHG_UT, F_DSG_OT, F_MOS_OT,
	F_NO_AUX, F_CELL_READ, F_CHG_SWITCH, F_DSG_SWITCH,
	F_COUNT
};

/* The system log's events per fault (syslog.h): when it's set, when it
 * clears; 0 none. Cell OVP / UVP add the cell */
static const uint8_t fault_event[F_COUNT][2] = {
	{ ev::CELL_OVP, ev::CELL_OVP_END }, { ev::CELL_UVP, ev::CELL_UVP_END },
	{ ev::CHG_OC, ev::CHG_OC_END }, { ev::DSG_OC, ev::DSG_OC_END },
	{ ev::CHG_SC, ev::CHG_SC_END }, { ev::SCP, ev::SCP_END },
	{ ev::CHG_OT, ev::CHG_OT_END }, { ev::CHG_UT, ev::CHG_UT_END },
	{ ev::DSG_OT, ev::DSG_OT_END }, { ev::MOS_OT, ev::MOS_OT_END },
	{ 0, 0 }, { 0, 0 },	// no aux: logged where it's checked
	{ ev::CHG_SWITCH_OFF, ev::CHG_SWITCH_ON }, { ev::DSG_SWITCH_OFF, ev::DSG_SWITCH_ON },
};

/* Events of this pass, written at its end under hw_lock() */
static uint8_t events[8];
static int event_count;

static void event(uint8_t code)
{
	if (code && event_count < (int)sizeof events)
		events[event_count++] = code;
}


/* After a pass (its switching done: the EEPROM takes ~10 ms a record,
 * the lock up to a balancer slice): this pass's events, the run clock
 * hourly */
static void write_events()
{
	if (!event_count && !syslog_clock_due())
		return;
	hw_lock();
	for (int k = 0; k < event_count; ++k)
		syslog_event(events[k]);
	event_count = 0;
	syslog_save_clock();
	hw_unlock();
}

static const char *const fault_name[F_COUNT] = {
	"cell OVP", "cell UVP", "charge over-current", "discharge over-current",
	"charge over-current (comparator)", "short circuit",
	"charge OTP", "charge UTP", "discharge OTP", "MOS OTP",
	"no aux frame", "cell reading invalid", "charge switch off", "discharge switch off",
};

#define BIT(f) (1u << (f))
static const uint32_t BLOCKS_CHG = BIT(F_OVP) | BIT(F_CHG_OC) | BIT(F_CHG_OC_HW) | BIT(F_CHG_OT)
	| BIT(F_CHG_UT) | BIT(F_MOS_OT) | BIT(F_NO_AUX) | BIT(F_CELL_READ) | BIT(F_CHG_SWITCH);
static const uint32_t BLOCKS_DSG = BIT(F_UVP) | BIT(F_DSG_OC) | BIT(F_SCP) | BIT(F_DSG_OT)
	| BIT(F_MOS_OT) | BIT(F_NO_AUX) | BIT(F_CELL_READ) | BIT(F_DSG_SWITCH);

struct Settings
{
	uint32_t uvp, uvpr, ovp, ovpr;
	uint32_t chg_ma, chg_oc_s, chg_oc_rec_s;
	uint32_t dsg_ma, dsg_oc_s, dsg_oc_rec_s, scp_rec_s;
	int32_t chg_ot, chg_otr, dsg_ot, dsg_otr, chg_ut, chg_utr, mos_ot, mos_otr;
	uint32_t cells, chg_on, dsg_on;
	uint32_t poweroff;
	uint32_t precharge_ms;		// setting 67
	uint32_t sleep_mv, sleep_s;
	bool sleep_on;
};

static Settings set;
static volatile uint32_t faults;	// read by the console without the lock
/* As the original: the MOSFETs follow the charge / discharge switches
 * (28, 29) unless a fault blocks them. "prot auto off" for manual tests */
static volatile bool auto_mode = true;
static volatile bool reload;
/* Debug ("prot measure off"): no checks, no cell readings, the aux receiver
 * off, the MOSFETs off */
static volatile bool measure_paused;
/* The task has seen measure_paused, between passes: no pass under way */
static volatile bool measure_acked;
#define PAUSE_ACK_MS 3000
static TaskHandle_t task;		// protect_reload() wakes it

/* Set by the comparator ISRs, taken by the task */
static volatile bool scp_hit, coc_hit;
/* When the short tripped: a repeat is timed from the trip, not from when
 * the task gets to it (up to PERIOD_MS later) */
static volatile TickType_t scp_hit_at;
static volatile uint32_t scp_delay_us = 1500;	// setting 32
static volatile uint32_t scp_wait_ms, coc_wait_ms;	// tick hook's part left; 0: none
static TickType_t scp_released;		// last recovery; 0: none yet
static uint8_t scp_repeats;
static volatile bool scp_locked;	// "SCP release failed"

/* Task state */
static TickType_t chg_oc_since, dsg_oc_since;	// 0: not over
static TickType_t chg_oc_at, dsg_oc_at, scp_at, coc_at;
static int ov_reads, uv_reads;
static uint32_t cell_min, cell_max;
static int cell_lo, cell_hi;
static int32_t current_ma;
static bool assist;		// discharge on for the charge current (ASSIST_ON_MA)
static bool chg_assist;		// charge on for the discharge current
/* MOSFETs not normal (system alarm bits 16 / 17, the original's
 * FUN_0800aca4 / FUN_0800a5f8): over 1 A through them for 30 s while
 * they're off. Kept until reset, as the original */
#define MOS_BAD_MA  1000
#define MOS_BAD_S   30
static TickType_t chg_bad_since, dsg_bad_since;
static bool chg_mos_bad, dsg_mos_bad;
static volatile bool temps_bypassed;	// SWITCH_NO_TEMP
static bool temp_abnormal;		// a sensor missing (system alarm bit 22)
/* Over-current: the highest current (mA, unsigned) since over the limit */
static int32_t chg_oc_peak, dsg_oc_peak;
static uint16_t last_mv[BOARD_CELLS];
static int last_count;
static TickType_t low_since;	// lowest cell under the power-off voltage; 0: not
/* Powered off by it; still running on probe power: no more switching */
static bool powered_off;
/* Smart sleep countdown, s (the app's "Time Enter Sleep"); after it hit 0,
 * seconds since */
static volatile uint32_t sleep_left;
static uint32_t sleep_over;
static TickType_t sleep_tick;
/* Charge limit: percent, 0 = off */
static uint8_t chg_upper, chg_lower;
/* Or on the highest cell, mV, 0 = off; since when over / under it */
static uint16_t chg_upper_mv, chg_lower_mv;
static TickType_t limit_hi_since, limit_lo_since;
/* Which limit was reached last (acted on); limit_init: set from a first
 * reading. limit_new: just set on the console, act at once */
static bool limit_high, limit_low, limit_init;
/* The upper switches off: charging was switched on under it. chg_was_on:
 * the switch at the last pass, to see it switched on (app, console) */
static bool limit_armed, chg_was_on;
static volatile bool limit_new;
/* Each change of the charge / discharge switch (charge limit, app,
 * console), for the app's frame 01: protect_switch_changes() */
static bool dsg_was_on;
static volatile uint32_t switch_changes;


/*
 * Settings as last read. An EEPROM that doesn't answer keeps each one: a
 * transient error mustn't swap a limit for its default, or reset the SOC
 * or the cell count through a "changed" value. Never read yet: the
 * default, but the MOSFET switches off (their default is on). A word that
 * reads but is blank or out of range still gives the default, as before
 */
static uint32_t settings_known[(setting::WORDS + 31) / 32];
static int unreadable;

static bool word_known(int w)
{
	return settings_known[w / 32] >> (w % 32) & 1;
}


static uint32_t keep(setting::Id id, uint32_t last, int k = 0)
{
	int w = id + k;
	uint32_t v;
	if (setting::read(id, v, k)) {
		settings_known[w / 32] |= 1u << (w % 32);
		return v;
	}
	++unreadable;
	return word_known(w) ? last : setting::default_of(id, k);
}


/* A MOSFET switch: never read yet and unreadable, off (not its default) */
static uint32_t keep_switch(setting::Id id, uint32_t last)
{
	if (!word_known(id))
		last = 0;
	uint32_t v = keep(id, last);
	return word_known(id) ? v : 0;
}


/* A record of this firmware's own: true when read; unread, the caller keeps its
 * values */
static bool read_record(uint16_t addr, uint8_t *b, int n)
{
	if (eeprom_read(addr, b, n))
		return true;
	++unreadable;
	return false;
}


static void read_settings()
{
	unreadable = 0;
	set.uvp = keep(setting::CELL_UVP, set.uvp);
	set.uvpr = keep(setting::CELL_UVPR, set.uvpr);
	set.ovp = keep(setting::CELL_OVP, set.ovp);
	set.ovpr = keep(setting::CELL_OVPR, set.ovpr);
	set.chg_ma = keep(setting::CHG_MA, set.chg_ma);
	set.chg_oc_s = keep(setting::CHG_OC_S, set.chg_oc_s);
	set.chg_oc_rec_s = keep(setting::CHG_OC_REC_S, set.chg_oc_rec_s);
	set.dsg_ma = keep(setting::DSG_MA, set.dsg_ma);
	set.dsg_oc_s = keep(setting::DSG_OC_S, set.dsg_oc_s);
	set.dsg_oc_rec_s = keep(setting::DSG_OC_REC_S, set.dsg_oc_rec_s);
	set.scp_rec_s = keep(setting::SCP_REC_S, set.scp_rec_s);
	scp_delay_us = keep(setting::SCP_DELAY_US, scp_delay_us);
	set.precharge_ms = keep(setting::PRECHARGE_S, set.precharge_ms / 1000) * 1000;
	// Temperatures: tenths of a degree, signed
	set.chg_ot = (int32_t)keep(setting::CHG_OT, (uint32_t)set.chg_ot);
	set.chg_otr = (int32_t)keep(setting::CHG_OTR, (uint32_t)set.chg_otr);
	set.dsg_ot = (int32_t)keep(setting::DSG_OT, (uint32_t)set.dsg_ot);
	set.dsg_otr = (int32_t)keep(setting::DSG_OTR, (uint32_t)set.dsg_otr);
	set.chg_ut = (int32_t)keep(setting::CHG_UT, (uint32_t)set.chg_ut);
	set.chg_utr = (int32_t)keep(setting::CHG_UTR, (uint32_t)set.chg_utr);
	set.mos_ot = (int32_t)keep(setting::MOS_OT, (uint32_t)set.mos_ot);
	set.mos_otr = (int32_t)keep(setting::MOS_OTR, (uint32_t)set.mos_otr);
	uint32_t cells = keep(setting::CELL_COUNT, set.cells);
	// A new cell count: the wires again, as the original
	if( set.cells && cells != set.cells ) {
		balance_wire_rescan();
		soc_reset("cell count changed");
	}
	set.cells = cells;
	set.poweroff = keep(setting::POWEROFF_MV, set.poweroff);

	// Charge limits, one at a time: the mV one if set
	uint8_t cl[4];
	if (read_record(EE_CHG_LIMIT, cl, 4)) {
		if (cl[0] == 0x5a && (uint8_t)(cl[1] + cl[2]) == cl[3] && cl[1] <= 100 && cl[2] < cl[1]) {
			chg_upper = cl[1];
			chg_lower = cl[2];
		} else {
			chg_upper = chg_lower = 0;
		}
	}
	uint8_t lm[6];
	if (read_record(EE_CHG_LIMIT_MV, lm, 6)) {
		uint16_t hi_mv = (uint16_t)(lm[1] | lm[2] << 8);
		uint16_t lo_mv = (uint16_t)(lm[3] | lm[4] << 8);
		if (lm[0] == 0x5a && (uint8_t)(lm[1] + lm[2] + lm[3] + lm[4]) == lm[5]
		    && hi_mv && hi_mv <= LIMIT_MV_MAX && lo_mv >= LIMIT_MV_MIN && lo_mv < hi_mv) {
			chg_upper_mv = hi_mv;
			chg_lower_mv = lo_mv;
		} else {
			chg_upper_mv = chg_lower_mv = 0;
		}
	}
	if (chg_upper_mv)
		chg_upper = chg_lower = 0;

	set.sleep_mv = keep(setting::SLEEP_MV, set.sleep_mv);
	uint8_t b[2];
	if (read_record(SWITCH_WORD, b, 2)) {
		set.sleep_on = (b[0] | b[1] << 8) & SWITCH_SLEEP;
		temps_bypassed = (b[0] | b[1] << 8) & SWITCH_NO_TEMP;
	}
	uint8_t h;
	if (read_record(SLEEP_HOURS, &h, 1))
		set.sleep_s = (h < 1 || h > 100 ? 24 : h) * 3600u;
	else if (!set.sleep_s)
		set.sleep_s = 24 * 3600u;
	static bool sleep_seeded;
	if( !sleep_seeded ) {
		sleep_seeded = true;
		sleep_left = set.sleep_s;
	}
	set.chg_on = keep_switch(setting::CHG_ON, set.chg_on);
	set.dsg_on = keep_switch(setting::DSG_ON, set.dsg_on);
	calib_load_current();
	calib_load_tables();
	static uint32_t capacity, soc0, soc100;
	capacity = keep(setting::CAPACITY_MAH, capacity);
	soc0 = keep(setting::SOC0_MV, soc0);
	soc100 = keep(setting::SOC100_MV, soc100);
	soc_settings(capacity, soc0, soc100);
	// Wire resistance per cell, uOhm: the cell readings subtract the drop
	static uint32_t wire[BOARD_CELLS];
	for( int n = 0; n < BOARD_CELLS; ++n ) {
		wire[n] = keep(setting::WIRE_UOHM, wire[n], n);
		cells_set_wire_uohm(n, wire[n]);
	}
	if (unreadable)
		log_printf("prot: settings: %d unreadable, kept as last read%s", unreadable,
			word_known(setting::CHG_ON) && word_known(setting::DSG_ON) ? "" : " (switches off until read)");
}


/* Comparators: no FreeRTOS calls here. The interrupt is above
 * configMAX_SYSCALL_INTERRUPT_PRIORITY (IRQ_PRIORITY): a ...FromISR call
 * asserts, which stopped the MCU until the watchdog (an SCP delay under
 * 1 ms trips from the interrupt itself: the 100 A board's EEPROM has 5).
 * xTaskGetTickCount() is a plain read of the 32-bit tick
 * (portTICK_TYPE_IS_ATOMIC) */
static void scp_trip()
{
	mosfet_discharge(false);
	scp_hit_at = xTaskGetTickCount();
	scp_hit = true;
}


static void coc_trip()
{
	mosfet_charge(false);
	coc_hit = true;
}


/* The trip delay's part under 1 ms: false if the line came back high */
static bool stays_low(uint16_t pin, uint32_t us)
{
	uint32_t cycles = us * (rcc_ahb_frequency / 1000000);
	uint32_t start = dwt_read_cycle_counter();
	int high = 0;
	while (dwt_read_cycle_counter() - start < cycles) {
		high = gpio_get(GPIOB, pin) ? high + 1 : 0;
		if (high >= 2)
			return false;
	}
	return true;
}


/* Diagnostics: busy waits in the comparator interrupts (they hold off
 * the Bluetooth UART's), how many, the longest in cycles */
static volatile uint32_t cmp_waits, cmp_wait_max;

/* Line low: filter, then trip at once or leave whole ms to the tick hook */
static void comparator_edge(uint16_t pin, uint32_t delay_us, volatile uint32_t &wait_ms, void (*trip)())
{
	if (gpio_get(GPIOB, pin) || wait_ms)
		return;
	uint32_t t0 = dwt_read_cycle_counter();
	bool low = stays_low(pin, delay_us % 1000);
	uint32_t took = dwt_read_cycle_counter() - t0;
	++cmp_waits;
	if (took > cmp_wait_max)
		cmp_wait_max = took;
	if (!low)
		return;
	if (delay_us >= 1000)
		wait_ms = delay_us / 1000;
	else
		trip();
}


void exti0_isr()
{
	exti_reset_request(EXTI0);
	resetinfo_scp_edge();
	comparator_edge(GPIO0, scp_delay_us, scp_wait_ms, scp_trip);
}


void exti3_isr()
{
	exti_reset_request(EXTI3);
	comparator_edge(GPIO3, scp_delay_us / 2, coc_wait_ms, coc_trip);
}


static void tick_wait(uint16_t pin, volatile uint32_t &wait_ms, void (*trip)())
{
	if (!wait_ms)
		return;
	if (gpio_get(GPIOB, pin))
		wait_ms = 0;		// back high: a glitch
	else if (!--wait_ms)
		trip();
}


/* Every 1 ms (configTICK_RATE_HZ), in the SysTick interrupt */
extern "C" void vApplicationTickHook()
{
	tick_wait(GPIO0, scp_wait_ms, scp_trip);
	tick_wait(GPIO3, coc_wait_ms, coc_trip);
}


static void set_fault(uint32_t &f, Fault which, bool on)
{
	if( on )
		f |= BIT(which);
	else
		f &= ~BIT(which);
}


static bool elapsed_s(TickType_t since, uint32_t s)
{
	return xTaskGetTickCount() - since >= pdMS_TO_TICKS(s * 1000);
}


/* Shorts kept coming back: the discharge switch off, saved, as the
 * original (event 0x42) */
/* After a watchdog or fault reset: the firmware hung or crashed, maybe in
 * a short (a supply sag). With the short still there, discharge on again
 * would trip, hang, reset over and over: the discharge switch goes off
 * (saved) until switched on in the app or the console */
static void unexpected_reset_off()
{
	uint8_t b[4] = { 0, 0, 0, 0 };
	hw_lock();
	bool ok = eeprom_write(1 + setting::DSG_ON * 4, b, sizeof b);
	hw_unlock();
	event(ev::DSG_SWITCH_OFF);
	log_printf("prot: watchdog or fault reset: discharge switch off until switched on%s",
		ok ? "" : " (EEPROM write failed)");
}


static void scp_lockout()
{
	scp_locked = true;
	set.dsg_on = 0;
	uint8_t b[4] = { 0, 0, 0, 0 };
	hw_lock();
	bool ok = eeprom_write(1 + setting::DSG_ON * 4, b, sizeof b);
	hw_unlock();
	event(ev::SCP_LOCKED);
	log_printf("prot: short circuit %d times right after recovery: discharge switch off%s, "
		"SCP release failed", SCP_REPEATS + 1, ok ? "" : " (EEPROM write failed)");
}


/* Measure, decide, switch */
static void check()
{
	uint32_t f = faults;
	TickType_t now = xTaskGetTickCount();

	// Cells, under the lock (shared with the balancer and the console)
	uint32_t mv[BOARD_CELLS];
	resetinfo_step(resetinfo::CELLS);
	hw_lock();
	bool was = cells_begin();
	for( int n = 0; n < (int)set.cells; ++n )
		mv[n] = cell_read_mv(n);
	cells_end(was);	// on while the balancer bursts
	cells_round_put(mv, (int)set.cells);	// for its next slice
	hw_unlock();
	resetinfo_step(resetinfo::CHECK);

	bool valid = true;
	cell_lo = cell_hi = 0;
	for( int n = 0; n < (int)set.cells; ++n ) {
		if( mv[n] < CELL_VALID_MIN || mv[n] > CELL_VALID_MAX )
			valid = false;
		if( mv[n] < mv[cell_lo] )
			cell_lo = n;
		if( mv[n] > mv[cell_hi] )
			cell_hi = n;
	}
	cell_min = mv[cell_lo];
	cell_max = mv[cell_hi];
	taskENTER_CRITICAL();
	for( int n = 0; n < (int)set.cells; ++n )
		last_mv[n] = (uint16_t)mv[n];
	last_count = (int)set.cells;
	taskEXIT_CRITICAL();
	// Readings right again: the wires again, as the original (its
	// sampling restarts with the scan once all cells are present)
	if( valid && (f & BIT(F_CELL_READ)) )
		balance_wire_rescan();
	set_fault(f, F_CELL_READ, !valid);

	uint32_t sum = 0;
	for( int n = 0; n < (int)set.cells; ++n )
		sum += mv[n];
	soc_update(valid, cell_min, cell_max, set.cells ? sum / set.cells : 0, sum);
	if( soc_save_due() ) {
		hw_lock();
		soc_save();
		hw_unlock();
	}

	if( valid ) {
		ov_reads = cell_max >= set.ovp ? ov_reads + 1 : 0;
		if( ov_reads >= OV_UV_READS )
			f |= BIT(F_OVP);
		else if( cell_max <= set.ovpr )
			f &= ~BIT(F_OVP);

		uv_reads = cell_min <= set.uvp ? uv_reads + 1 : 0;
		if( uv_reads >= OV_UV_READS )
			f |= BIT(F_UVP);
		else if( cell_min >= set.uvpr )
			f &= ~BIT(F_UVP);
	} else {
		// Consecutive: an invalid reading between breaks the run
		ov_reads = uv_reads = 0;
	}

	// Current and temperatures from the aux chip
	AuxCurrent cur;
	int16_t t[AUX_NTC];
	uint32_t frame;
	bool aux = aux_current(cur) && aux_temps(t, &frame);
	set_fault(f, F_NO_AUX, !aux);
	// The log as the original: lost once no frame came for a while (at
	// start too: from the start, as aux_current()'s timeout), restored
	// only after a lost (not each power-on, the fault set until the first
	// frame)
	static bool aux_lost_logged;
	if (!aux && !aux_lost_logged && xTaskGetTickCount() >= pdMS_TO_TICKS(AUX_TIMEOUT_MS)) {
		event(ev::AUX_LOST);
		aux_lost_logged = true;
	} else if (aux && aux_lost_logged) {
		event(ev::AUX_BACK);
		aux_lost_logged = false;
	}
	if( aux ) {
		current_ma = cur.ma;

		// Over-current: over the limit for the delay, back after the recovery
		if( cur.ma > (int32_t)set.chg_ma ) {
			if (!chg_oc_since) {
				chg_oc_since = now;
				chg_oc_peak = 0;
			}
			if (cur.ma > chg_oc_peak)
				chg_oc_peak = cur.ma;
			if( elapsed_s(chg_oc_since, set.chg_oc_s) && !(f & BIT(F_CHG_OC)) ) {
				f |= BIT(F_CHG_OC);
				chg_oc_at = now;
			}
		} else {
			chg_oc_since = 0;
		}
		if( (f & BIT(F_CHG_OC)) && elapsed_s(chg_oc_at, set.chg_oc_rec_s) )
			f &= ~BIT(F_CHG_OC);

		if( -cur.ma > (int32_t)set.dsg_ma ) {
			if (!dsg_oc_since) {
				dsg_oc_since = now;
				dsg_oc_peak = 0;
			}
			if (-cur.ma > dsg_oc_peak)
				dsg_oc_peak = -cur.ma;
			if( elapsed_s(dsg_oc_since, set.dsg_oc_s) && !(f & BIT(F_DSG_OC)) ) {
				f |= BIT(F_DSG_OC);
				dsg_oc_at = now;
			}
		} else {
			dsg_oc_since = 0;
		}
		if( (f & BIT(F_DSG_OC)) && elapsed_s(dsg_oc_at, set.dsg_oc_rec_s) )
			f &= ~BIT(F_DSG_OC);

		// Current through MOSFETs that are off: they've failed short
		MosState ms = mosfet_state();
		if (!ms.charge && cur.ma > MOS_BAD_MA) {
			if (!chg_bad_since)
				chg_bad_since = now;
			if (!chg_mos_bad && elapsed_s(chg_bad_since, MOS_BAD_S)) {
				chg_mos_bad = true;
				event(ev::CHG_MOS_BAD);
				log_printf("prot: charge MOSFETs not normal: %ld mA charging with them off", (long)cur.ma);
			}
		} else {
			chg_bad_since = 0;
		}
		// (not while precharging: the pulses carry the load)
		if (!ms.discharge && !precharge_running() && -cur.ma > MOS_BAD_MA) {
			if (!dsg_bad_since)
				dsg_bad_since = now;
			if (!dsg_mos_bad && elapsed_s(dsg_bad_since, MOS_BAD_S)) {
				dsg_mos_bad = true;
				event(ev::DSG_MOS_BAD);
				log_printf("prot: discharge MOSFETs not normal: %ld mA discharging with them off", (long)-cur.ma);
			}
		} else {
			dsg_bad_since = 0;
		}

		// Temperatures: battery sensors fitted, and the MOSFET one. A missing
		// one is an alarm (bit 22), unless the battery ones are bypassed
		temp_abnormal = t[AUX_NTC_MOS] == AUX_NO_SENSOR;
		for (int k = 0; k < BATTERY_NTC && !temps_bypassed; ++k)
			if (t[k] == AUX_NO_SENSOR)
				temp_abnormal = true;
		if (temps_bypassed)
			f &= ~(BIT(F_CHG_OT) | BIT(F_DSG_OT) | BIT(F_CHG_UT));
		int32_t tmax = -10000, tmin = 10000;
		for( int k = 0; k < BATTERY_NTC; ++k ) {
			if (t[k] == AUX_NO_SENSOR || temps_bypassed)
				continue;
			if( t[k] > tmax ) tmax = t[k];
			if( t[k] < tmin ) tmin = t[k];
		}
		// Set only when two frames in a row are over: one bad frame the
		// check sum let through (an 8-bit sum: two bit errors can cancel
		// out) doesn't switch off. Released at once, as before
		uint32_t over = 0;
		if( tmax > -10000 ) {
			if( tmax >= set.chg_ot ) over |= BIT(F_CHG_OT);
			else if( tmax <= set.chg_otr ) f &= ~BIT(F_CHG_OT);
			if( tmax >= set.dsg_ot ) over |= BIT(F_DSG_OT);
			else if( tmax <= set.dsg_otr ) f &= ~BIT(F_DSG_OT);
			if( tmin <= set.chg_ut ) over |= BIT(F_CHG_UT);
			else if( tmin >= set.chg_utr ) f &= ~BIT(F_CHG_UT);
		}
		int32_t mos = t[AUX_NTC_MOS];
		if( mos != AUX_NO_SENSOR ) {
			if( mos >= set.mos_ot ) over |= BIT(F_MOS_OT);
			else if( mos <= set.mos_otr ) f &= ~BIT(F_MOS_OT);
		}
		static uint32_t last_frame, over_before, confirmed;
		if (frame != last_frame) {
			confirmed = over & over_before;
			over_before = over;
			last_frame = frame;
		}
		f |= confirmed & over;
	}

	// Comparators: the ISR switched off; recover after the SCP recovery
	// time, once the line is high again
	if (scp_hit) {
		scp_hit = false;
		bool repeat = scp_released && scp_hit_at - scp_released < pdMS_TO_TICKS(SCP_REPEAT_MS);
		scp_repeats = repeat ? scp_repeats + 1 : 0;
		if (scp_repeats < SCP_REPEATS) {
			f |= BIT(F_SCP);
			scp_at = now;
		} else {
			scp_repeats = 0;
			scp_lockout();
		}
	}
	if ((f & BIT(F_SCP)) && gpio_get(GPIOB, GPIO0) && elapsed_s(scp_at, set.scp_rec_s)) {
		f &= ~BIT(F_SCP);
		scp_released = now ? now : 1;
	}
	if (scp_locked && set.dsg_on) {
		scp_locked = false;
		log_printf("prot: discharge switch on: SCP release failed cleared");
	}
	if (coc_hit) {
		coc_hit = false;
		f |= BIT(F_CHG_OC_HW);
		coc_at = now;
	}
	if ((f & BIT(F_CHG_OC_HW)) && gpio_get(GPIOB, GPIO3) && elapsed_s(coc_at, set.scp_rec_s))
		f &= ~BIT(F_CHG_OC_HW);

	// Power-off voltage
	int32_t ma = current_ma < 0 ? -current_ma : current_ma;
	if( valid && aux && cell_min <= set.poweroff && ma <= POWEROFF_MAX_MA ) {
		if( !low_since ) {
			low_since = now ? now : 1;
			log_printf("prot: cell %d at %lu mV, power-off voltage %lu: off in %d s",
				cell_lo + 1, (unsigned long)cell_min, (unsigned long)set.poweroff, POWEROFF_S);
		}
		if( elapsed_s(low_since, POWEROFF_S) ) {
			low_since = 0;
			log_printf("prot: power-off voltage held %d s: power off", POWEROFF_S);
			powered_off = true;
			power_off(ev::POWEROFF_LOW);
			return;
		}
	} else if( low_since ) {
		low_since = 0;
		log_printf("prot: power-off countdown cancelled");
	}

	// Smart sleep, once a second
	if( now - sleep_tick >= pdMS_TO_TICKS(1000) || !sleep_tick ) {
		sleep_tick = now ? now : 1;
		if( set.sleep_on && valid && aux && ma < SLEEP_MAX_MA && cell_min <= set.sleep_mv ) {
			if( sleep_left > set.sleep_s )
				sleep_left = set.sleep_s;
			if( sleep_left ) {
				--sleep_left;
				if( !sleep_left ) {
					// As the original: logged now, off ~21 s later
					event(ev::SMART_SLEEP);
					log_printf("prot: smart sleep: %lu s at or under %lu mV, power off in %d s",
						(unsigned long)set.sleep_s, (unsigned long)set.sleep_mv, SLEEP_GRACE_S);
				}
			} else if( ++sleep_over > SLEEP_GRACE_S ) {
				log_printf("prot: smart sleep: power off");
				powered_off = true;
				power_off(0);
				return;
			}
		} else {
			if( !sleep_left && sleep_over )
				log_printf("prot: smart sleep cancelled");
			sleep_left = set.sleep_s;
			sleep_over = 0;
		}
	}

	// Charge limit: reached (the mV one held for its time) or not
	bool hi = false, lo = false, lo_left = false, known = false;
	uint8_t pct;
	uint32_t rem, cap;
	if (chg_upper_mv) {
		if (valid) {
			known = true;
			if (cell_max < chg_upper_mv)
				limit_hi_since = 0;
			else if (!limit_hi_since)
				limit_hi_since = now ? now : 1;
			if (cell_max > chg_lower_mv)
				limit_lo_since = 0;
			else if (!limit_lo_since)
				limit_lo_since = now ? now : 1;
			// At start: where it is now, no wait
			hi = limit_hi_since && (!limit_init || elapsed_s(limit_hi_since, LIMIT_HOLD_S));
			lo = limit_lo_since && (!limit_init || elapsed_s(limit_lo_since, LIMIT_RELEASE_S));
			lo_left = cell_max > chg_lower_mv;
		} else {
			limit_hi_since = limit_lo_since = 0;
		}
	} else if (chg_upper && soc_get(pct, rem, cap)) {
		known = true;
		// Whole percents reached, not the rounded one: 80 is 80.0, not 79.5
		pct = cap ? (uint8_t)((uint64_t)rem * 100 / cap) : 0;
		hi = pct >= chg_upper;
		lo = pct <= chg_lower;
		lo_left = !lo;
	}
	// limit_new waits for the pass that reads the new limit
	if (!chg_upper_mv && !chg_upper) {
		limit_init = false;
	} else if (known) {
		if (limit_new) {
			limit_new = false;
			limit_init = true;
			limit_low = false;
			limit_armed = true;
		}
		int to = -1;		// the switch to set: 0 / 1
		if (!limit_init) {
			limit_init = true;
			limit_low = lo;
			limit_armed = !hi;
		} else {
			if (set.chg_on && !chg_was_on)
				limit_armed = !hi;	// on by hand: to the upper, or to full
			if (hi && limit_armed) {
				limit_armed = false;
				if (set.chg_on)
					to = 0;
			} else if (lo && !limit_low) {
				limit_low = true;
				limit_armed = true;
				if (!set.chg_on)
					to = 1;
			} else if (lo_left) {
				limit_low = false;
			}
		}
		limit_high = hi;
		if (to >= 0) {
			uint32_t v = (uint32_t)to;
			uint8_t b[4] = { (uint8_t)v, 0, 0, 0 };
			hw_lock();
			bool ok = eeprom_write(1 + setting::CHG_ON * 4, b, 4);
			hw_unlock();
			if (ok)
				set.chg_on = v;
			if (chg_upper_mv)
				log_printf("prot: highest cell %lu mV, charge limit %u mV: charge switch %s%s",
					(unsigned long)cell_max, to ? chg_lower_mv : chg_upper_mv, to ? "on" : "off",
					ok ? "" : ", EEPROM write failed");
			else
				log_printf("prot: SOC %u%%, charge limit %u%%: charge switch %s%s", pct,
					to ? chg_lower : chg_upper, to ? "on" : "off", ok ? "" : ", EEPROM write failed");
		}
	}

	if (!!set.chg_on != chg_was_on || !!set.dsg_on != dsg_was_on)
		++switch_changes;
	chg_was_on = set.chg_on;
	dsg_was_on = set.dsg_on;
	set_fault(f, F_CHG_SWITCH, !set.chg_on);
	set_fault(f, F_DSG_SWITCH, !set.dsg_on);

	// Log what changed. The switches: not the first pass (off from the
	// start isn't news)
	static bool first_pass = true;
	uint32_t changed = f ^ faults;
	for( int k = 0; k < F_COUNT; ++k ) {
		if (!(changed & BIT(k)))
			continue;
		bool on = f & BIT(k);
		if (!(first_pass && (k == F_CHG_SWITCH || k == F_DSG_SWITCH))) {
			uint8_t e = fault_event[k][on ? 0 : 1];
			if (on && k == F_OVP)
				e = (uint8_t)(e + cell_hi);
			else if (on && k == F_UVP)
				e = (uint8_t)(e + cell_lo);
			event(e);
		}
		bool chg_oc = k == F_CHG_OC;
		if ((f & BIT(k)) && (chg_oc || k == F_DSG_OC)) {
			// At which current: now, the peak over the delay, the limit
			int32_t now_ma = chg_oc ? current_ma : -current_ma;
			int32_t peak = chg_oc ? chg_oc_peak : dsg_oc_peak;
			uint32_t lim = chg_oc ? set.chg_ma : set.dsg_ma;
			log_printf("prot: %s SET at %ld.%02ld A (peak %ld.%02ld A over %lu s, limit %lu.%02lu A)",
				fault_name[k], (long)(now_ma / 1000), (long)(now_ma % 1000 / 10), (long)(peak / 1000),
				(long)(peak % 1000 / 10), (unsigned long)(chg_oc ? set.chg_oc_s : set.dsg_oc_s),
				(unsigned long)(lim / 1000), (unsigned long)(lim % 1000 / 10));
		} else {
			log_printf("prot: %s %s", fault_name[k], f & BIT(k) ? "SET" : "cleared");
		}
	}
	faults = f;
	first_pass = false;

	// Paused during this pass (prot measure off): no switching
	if (measure_paused)
		return;

	// Switch
	MosState m = mosfet_state();
	// Blocked, but discharging: on for the
	// discharge current, as the original. Not after a short, nor without a
	// current reading
	const uint32_t NO_ASSIST = BIT(F_SCP) | BIT(F_CHG_OC_HW) | BIT(F_NO_AUX);
	bool was_chg_assist = chg_assist;
	chg_assist = auto_mode && (f & BLOCKS_CHG) && !scp_hit && !(f & NO_ASSIST)
		&& -current_ma > (was_chg_assist ? ASSIST_OFF_MA : ASSIST_ON_MA);
	if (chg_assist) {
		if (!m.charge) {
			mosfet_charge(true);
			m.charge = true;
			log_printf("prot: charge on while discharging (%ld mA, charge blocked)", (long)-current_ma);
		}
	} else if ((f & BLOCKS_CHG) && m.charge) {
		mosfet_charge(false);
		m.charge = false;
		log_printf(was_chg_assist ? "prot: charge off (discharging stopped)" : "prot: charge off");
	}
	// Blocked, but charging: on for the charge current, as the original
	bool was_assist = assist;
	assist = auto_mode && (f & BLOCKS_DSG) && !scp_hit
		&& !(f & NO_ASSIST) && current_ma > (was_assist ? ASSIST_OFF_MA : ASSIST_ON_MA);
	if (assist) {
		if (!m.discharge || precharge_running()) {
			precharge_abort();
			mosfet_precharge(false);
			mosfet_discharge(true);
			log_printf("prot: discharge on while charging (%ld mA, discharge blocked)", (long)current_ma);
		}
	} else if ((f & BLOCKS_DSG) && (m.discharge || m.precharge || precharge_running())) {
		precharge_abort();
		mosfet_discharge(false);
		mosfet_precharge(false);
		log_printf(was_assist ? "prot: discharge off (charging stopped)" : "prot: discharge off");
	}
	// Measuring build (Makefile): mosfet.cpp refuses, don't ask each pass
	if( !auto_mode || NOSWITCH )
		return;
	if( !(f & BLOCKS_CHG) && !m.charge ) {
		mosfet_charge(true);
		log_printf("prot: charge on (auto)");
	}
	// On through the precharge (precharge.h): its task switches on at the end
	if (!(f & BLOCKS_DSG) && !m.discharge && !scp_hit && precharge_start(set.precharge_ms, "auto"))
		log_printf("prot: discharge on (auto%s)", set.precharge_ms ? ", precharge first" : "");
}


/* Comparator interrupts. Not before the lines have settled: at power-up
 * they glitch low, which would block charging for the recovery time */
#define COMPARATOR_SETTLE_MS 500

static void comparators_enable()
{
	dwt_enable_cycle_counter();
	exti_select_source(EXTI0 | EXTI3, GPIOB);
	exti_set_trigger(EXTI0 | EXTI3, EXTI_TRIGGER_FALLING);
	exti_reset_request(EXTI0 | EXTI3);
	exti_enable_request(EXTI0 | EXTI3);
	nvic_set_priority(NVIC_EXTI0_IRQ, IRQ_PRIORITY);
	nvic_set_priority(NVIC_EXTI3_IRQ, IRQ_PRIORITY);
	nvic_clear_pending_irq(NVIC_EXTI0_IRQ);
	nvic_clear_pending_irq(NVIC_EXTI3_IRQ);
	nvic_enable_irq(NVIC_EXTI0_IRQ);
	nvic_enable_irq(NVIC_EXTI3_IRQ);
}


static void protect_task(void *)
{
	vTaskDelay(pdMS_TO_TICKS(COMPARATOR_SETTLE_MS));
	comparators_enable();
	// Already low: a real trip, the edge is gone
	if( !gpio_get(GPIOB, GPIO0) ) {
		mosfet_discharge(false);
		scp_hit_at = xTaskGetTickCount();
		scp_hit = true;
	}
	if( !gpio_get(GPIOB, GPIO3) ) {
		mosfet_charge(false);
		coc_hit = true;
	}

	// The system log and the run clock first: events from here on
	hw_lock();
	syslog_start();
	hw_unlock();
	if (resetinfo_unexpected())
		unexpected_reset_off();

	TickType_t settings_at = 0;
	bool first = true;
	TickType_t last = xTaskGetTickCount();
	for( ;; ) {
		// Each pass: a stuck task or interrupt resets the MCU
		watchdog_feed();
		if( first || reload || elapsed_s(settings_at, SETTINGS_MS / 1000) ) {
			reload = false;
			resetinfo_step(resetinfo::SETTINGS);
			hw_lock();
			read_settings();
			hw_unlock();
			settings_at = xTaskGetTickCount();
			first = false;
		}
		if( powered_off ) {
			// Still fed: the board may stay powered (the button held), and
			// a watchdog reset would latch the power on again
			vTaskDelay(pdMS_TO_TICKS(1000));
			continue;
		}
		if (measure_paused) {
			measure_acked = true;
			vTaskDelay(pdMS_TO_TICKS(PERIOD_MS));
			last = xTaskGetTickCount();
			continue;
		}
		check();
		resetinfo_step(resetinfo::EVENTS);
		write_events();
		resetinfo_step(resetinfo::IDLE);
		// Diagnostics: comparator interrupt waits, logged as they come
		static uint32_t waits_logged;
		if (cmp_waits != waits_logged) {
			uint32_t n, us;
			protect_comparator_waits(n, us);
			log_printf("prot: comparator interrupt waits %lu, longest %lu us", (unsigned long)n,
				(unsigned long)us);
			waits_logged = n;
		}
		// Until the next pass, or at once on protect_reload(): an app
		// switch acts in ~30 ms, not up to PERIOD_MS later. A pass so woken
		// starts the period again. A late pass (it waited on hw_lock(), a
		// balancer slice holds it 1 s) starts it again from now too: making
		// the missed passes up ran two cell scans back to back after each
		// slice, to no use
		TickType_t now = xTaskGetTickCount();
		if ((int32_t)(last + pdMS_TO_TICKS(PERIOD_MS) - now) <= 0)
			last = now;
		TickType_t next = last + pdMS_TO_TICKS(PERIOD_MS);
		if (ulTaskNotifyTake(pdTRUE, next - now))
			last = xTaskGetTickCount();
		else
			last = next;
	}
}


void protect_init()
{
	rcc_periph_clock_enable(RCC_GPIOB);
	rcc_periph_clock_enable(RCC_AFIO);

	// Until the first check: everything blocked
	faults = BIT(F_NO_AUX);

	xTaskCreate(protect_task, "prot", 320, nullptr, 2, &task);
}


static bool allowed(uint32_t blocks, const char **why)
{
	uint32_t f = faults & blocks;
	if( why ) {
		*why = nullptr;
		for( int k = 0; k < F_COUNT && f; ++k )
			if( f & BIT(k) ) {
				*why = fault_name[k];
				break;
			}
	}
	return !f;
}


int protect_cells(uint16_t mv[BOARD_CELLS])
{
	taskENTER_CRITICAL();
	int n = last_count;
	memcpy(mv, last_mv, sizeof last_mv);
	taskEXIT_CRITICAL();
	return n;
}


/* charge on|off, discharge on|off: the app's switches (settings CHG_ON,
 * DSG_ON, saved), as if set from the app. Under hw_lock() (console) */
void protect_switch_command(int argc, char **argv)
{
	bool chg = !strcmp(argv[0], "charge");
	setting::Id id = chg ? setting::CHG_ON : setting::DSG_ON;
	if (argc == 1) {
		uint32_t v;
		if (eeprom_setting_read(id, 0, 0, 1, false, v))
			console_printf("%s switch %s\r\n", argv[0], v ? "on" : "off");
		else
			console_printf("%s switch: EEPROM unreadable\r\n", argv[0]);
		return;
	}
	bool on = !strcmp(argv[1], "on");
	if (argc != 2 || (!on && strcmp(argv[1], "off"))) {
		console_printf("%s on|off: the switch, as in the app\r\n", argv[0]);
		return;
	}
	uint8_t b[4] = { (uint8_t)on, 0, 0, 0 };
	uint8_t back[4];
	if (!eeprom_write(1 + id * 4, b, 4) || !eeprom_read(1 + id * 4, back, 4) || memcmp(b, back, 4)) {
		console_printf("%s switch: EEPROM write failed\r\n", argv[0]);
		return;
	}
	log_printf("prot: %s switch set %s (console)", argv[0], on ? "on" : "off");
	protect_reload();
}


void protect_comparator_waits(uint32_t &count, uint32_t &max_us)
{
	count = cmp_waits;
	max_us = cmp_wait_max / (rcc_ahb_frequency / 1000000);
}


void protect_charge_limit(uint8_t &upper_pct, uint16_t &upper_mv)
{
	upper_mv = chg_upper_mv;
	upper_pct = chg_upper_mv ? 0 : chg_upper;
}


bool protect_charge_limit_valid(uint8_t kind, uint16_t upper, uint16_t lower)
{
	switch (kind) {
	case LIMIT_OFF:
		return true;
	case LIMIT_SOC:
		return upper >= 1 && upper <= 100 && lower < upper;
	case LIMIT_MV:
		return upper <= LIMIT_MV_MAX && lower >= LIMIT_MV_MIN && lower < upper;
	}
	return false;
}


bool protect_set_charge_limit(uint8_t kind, uint16_t upper, uint16_t lower)
{
	if (!protect_charge_limit_valid(kind, upper, lower))
		return false;
	// One kind at a time: the other written off
	uint8_t hi = kind == LIMIT_SOC ? (uint8_t)upper : 0, lo = kind == LIMIT_SOC ? (uint8_t)lower : 0;
	uint16_t hi_mv = kind == LIMIT_MV ? upper : 0, lo_mv = kind == LIMIT_MV ? lower : 0;
	uint8_t cl[4] = { 0x5a, hi, lo, (uint8_t)(hi + lo) };
	uint8_t lm[6] = { 0x5a, (uint8_t)hi_mv, (uint8_t)(hi_mv >> 8), (uint8_t)lo_mv,
		(uint8_t)(lo_mv >> 8), 0 };
	lm[5] = (uint8_t)(lm[1] + lm[2] + lm[3] + lm[4]);
	if (!eeprom_write(EE_CHG_LIMIT, cl, 4) || !eeprom_write(EE_CHG_LIMIT_MV, lm, 6))
		return false;
	// As the next read of the settings gives them (readers before it)
	chg_upper = hi;
	chg_lower = lo;
	chg_upper_mv = hi_mv;
	chg_lower_mv = lo_mv;
	reload = true;
	limit_new = true;
	if (hi_mv)
		log_printf("prot: charge limit %u mV (highest cell), again under %u mV", hi_mv, lo_mv);
	else if (hi)
		log_printf("prot: charge limit %u%%, again under %u%%", hi, lo);
	else
		log_printf("prot: charge limit off");
	return true;
}


uint32_t protect_switch_changes()
{
	return switch_changes;
}


void protect_charge_limit_state(ChargeLimitState &st)
{
	st.kind = chg_upper_mv ? LIMIT_MV : chg_upper ? LIMIT_SOC : LIMIT_OFF;
	st.upper_pct = chg_upper_mv ? 0 : chg_upper;
	st.lower_pct = chg_upper_mv ? 0 : chg_lower;
	st.upper_mv = chg_upper_mv;
	st.lower_mv = chg_lower_mv;
	st.upper_reached = st.kind != LIMIT_OFF && limit_high;
	st.lower_reached = st.kind != LIMIT_OFF && limit_low;
	st.armed = st.kind != LIMIT_OFF && limit_armed;
}


void protect_reload()
{
	reload = true;
	if (task)
		xTaskNotifyGive(task);
}


uint32_t protect_sleep_s()
{
	return sleep_left;
}


bool protect_auto()
{
	return auto_mode;
}


bool protect_cells_ok()
{
	return !(faults & BIT(F_CELL_READ));
}


void protect_short_circuit()
{
	mosfet_discharge(false);
	scp_hit_at = xTaskGetTickCount();
	scp_hit = true;
}


uint32_t protect_alarms()
{
	// Faults to the app's bits, as the original sets them (MosCtrlC /
	// MosCtrlD, FUN_0800ad14 / FUN_0800a65e)
	static const uint8_t BIT_OF[F_COUNT] = {
		4,	// cell OVP: the app's "battery is fully charged"
		11,	// cell UVP
		6,	// charge over-current
		13,	// discharge over-current
		7,	// charge over-current (comparator): "charge short current"
		14,	// short circuit
		8,	// charge OTP
		9,	// charge UTP
		15,	// discharge OTP
		1,	// MOS OTP
		10,	// no aux frame: "CPUAUX anomaly"
		0xff, 0xff, 0xff,	// cell reading invalid, the switches: none
	};
	uint32_t f = faults, a = 0;
	for (int k = 0; k < F_COUNT; ++k)
		if ((f & BIT(k)) && BIT_OF[k] < 32)
			a |= 1u << BIT_OF[k];
	if (chg_mos_bad)
		a |= 1u << 16;		// charging MOS not normal
	if (dsg_mos_bad)
		a |= 1u << 17;		// discharging MOS not normal
	if (temp_abnormal)
		a |= 1u << 22;		// temp sensor abnormal
	if (scp_locked)
		a |= 1u << 24;		// SCP release failed
	return a;
}


void protect_shutdown()
{
	// No more switching on by itself (auto mode, the assists): the board
	// stays powered while the button is held, or from the debug probe
	auto_mode = false;
	precharge_abort();
}


bool protect_temps_bypassed()
{
	return temps_bypassed;
}


bool protect_charge_allowed(const char **why)
{
	return allowed(BLOCKS_CHG, why);
}


bool protect_discharge_allowed(const char **why)
{
	return allowed(BLOCKS_DSG, why);
}


void protect_status()
{
	uint32_t f = faults;
	if (measure_paused)
		console_printf("Protect  PAUSED (prot measure off): no checks, no cell or current readings\r\n");
	console_printf("Protect  %s, charge %s, discharge %s\r\n", auto_mode ? "auto" : "manual",
		f & BLOCKS_CHG ? "BLOCKED" : "allowed", f & BLOCKS_DSG ? "BLOCKED" : "allowed");
	if( f ) {
		console_printf("        ");
		for( int k = 0; k < F_COUNT; ++k )
			if( f & BIT(k) )
				console_printf(" [%s]", fault_name[k]);
		console_printf("\r\n");
	}
	const char *where = limit_high && set.chg_on ? ": over the upper, switched on: to full"
		: limit_high ? ": upper reached" : limit_low ? ": lower reached"
		: set.chg_on && limit_armed ? ": charging to the upper" : "";
	if( chg_upper )
		console_printf("         charge limit %u%% / %u%%%s\r\n", chg_upper, chg_lower, where);
	if (chg_upper_mv)
		console_printf("         charge limit %u / %u mV, highest cell%s\r\n", chg_upper_mv,
			chg_lower_mv, where);
	if( set.sleep_on )
		console_printf("         smart sleep in %lu s (under %lu mV, |I| < %d mA)\r\n",
			(unsigned long)sleep_left, (unsigned long)set.sleep_mv, SLEEP_MAX_MA);
	TickType_t since = low_since;
	if( since )
		console_printf("         power-off voltage %lu mV: off in %lu s\r\n", (unsigned long)set.poweroff,
			(unsigned long)(POWEROFF_S - (xTaskGetTickCount() - since) / configTICK_RATE_HZ));
}


void protect_command(int argc, char **argv)
{
	if( argc == 3 && !strcmp(argv[1], "auto") ) {
		bool on = !strcmp(argv[2], "on");
		if( !on && strcmp(argv[2], "off") ) {
			console_printf("prot auto on|off\r\n");
			return;
		}
		auto_mode = on;
		log_printf("prot: auto %s", on ? "on" : "off");
	} else if (argc == 3 && !strcmp(argv[1], "measure")) {
		bool on = !strcmp(argv[2], "on");
		if (!on && strcmp(argv[2], "off")) {
			console_printf("prot measure on|off\r\n");
			return;
		}
		if (!on) {
			measure_acked = false;
			measure_paused = true;
			// A pass may be under way, waiting for the lock the console
			// holds: let it go, until the task says it's between passes
			// (check() also looks at the flag before switching)
			hw_unlock();
			TickType_t t0 = xTaskGetTickCount();
			while (!measure_acked && !powered_off
			       && xTaskGetTickCount() - t0 < pdMS_TO_TICKS(PAUSE_ACK_MS))
				vTaskDelay(pdMS_TO_TICKS(10));
			hw_lock();
			if (!measure_acked && !powered_off)
				log_printf("prot: measure off: the task didn't answer in %d ms", PAUSE_ACK_MS);
			precharge_abort();
			mosfet_precharge(false);
			mosfet_charge(false);
			mosfet_discharge(false);
			aux_receive(false);
		} else {
			aux_receive(true);
			measure_paused = false;
			protect_reload();
		}
		log_printf("prot: measuring %s%s", on ? "on" : "off (no checks, MOSFETs off)",
			!on && balance_running() ? "; the balancer still reads cells: bal stop" : "");
		return;
	} else if( argc >= 2 && !strcmp(argv[1], "limit") ) {
		// One kind at a time: setting one clears the other
		int hi = -1, lo = -1, hi_mv = 0, lo_mv = 0;
		if( argc == 3 && !strcmp(argv[2], "off") ) {
			hi = lo = 0;
		} else if (argc == 5 && !strcmp(argv[2], "mv")) {
			hi_mv = atoi(argv[3]);
			lo_mv = atoi(argv[4]);
			if (hi_mv > LIMIT_MV_MAX || lo_mv < LIMIT_MV_MIN || lo_mv >= hi_mv)
				hi_mv = -1;
			else
				hi = lo = 0;
		} else if( argc == 4 ) {
			hi = atoi(argv[2]);
			lo = atoi(argv[3]);
			if( hi < 1 || hi > 100 || lo < 0 || lo >= hi )
				hi = -1;
		}
		if( hi < 0 || hi_mv < 0 ) {
			console_printf("prot limit <upper %%> <lower %%>      SOC, lower < upper <= 100\r\n"
				"prot limit mv <upper> <lower>       highest cell, %d <= lower < upper <= %d\r\n"
				"prot limit off\r\n", LIMIT_MV_MIN, LIMIT_MV_MAX);
			return;
		}
		bool ok = hi_mv ? protect_set_charge_limit(LIMIT_MV, (uint16_t)hi_mv, (uint16_t)lo_mv)
			: protect_set_charge_limit(hi ? LIMIT_SOC : LIMIT_OFF, (uint16_t)hi, (uint16_t)lo);
		if (!ok) {
			console_printf("prot: EEPROM write failed\r\n");
			return;
		}
	} else if( argc != 1 ) {
		console_printf("prot | prot auto on|off | prot measure on|off | prot limit <upper %%> <lower %%> | "
			"prot limit mv <upper> <lower> | prot limit off\r\n");
		return;
	}

	protect_status();
	console_printf("cells %lu..%lu mV (cell %d..%d), current %ld mA\r\n",
		(unsigned long)cell_min, (unsigned long)cell_max, cell_lo + 1, cell_hi + 1,
		(long)current_ma);
	console_printf("OVP %lu/%lu  UVP %lu/%lu mV  charge %lu mA %lu s  discharge %lu mA %lu s\r\n",
		(unsigned long)set.ovp, (unsigned long)set.ovpr, (unsigned long)set.uvp,
		(unsigned long)set.uvpr, (unsigned long)set.chg_ma, (unsigned long)set.chg_oc_s,
		(unsigned long)set.dsg_ma, (unsigned long)set.dsg_oc_s);
	console_printf("OTP charge %ld/%ld  discharge %ld/%ld  UTP %ld/%ld  MOS %ld/%ld (0.1 C)\r\n",
		(long)set.chg_ot, (long)set.chg_otr, (long)set.dsg_ot, (long)set.dsg_otr,
		(long)set.chg_ut, (long)set.chg_utr, (long)set.mos_ot, (long)set.mos_otr);
}
