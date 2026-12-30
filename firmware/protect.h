#ifndef PROTECT_H
#define PROTECT_H

#include <stdint.h>

#include "cells.h"

/*
 * Protection, from the EEPROM settings (README "EEPROM settings"): a task
 * checks cells, current and temperatures every 500 ms and keeps the charge
 * and discharge MOSFETs off while a fault blocks them.
 *
 * Charge blocked by:    cell OVP (3, until all cells <= OVP recovery 4),
 *                       charge over-current (11 for 12 s, recovers 13 s
 *                       later), PB3 comparator (same recovery), charge OTP
 *                       (19/20), charge UTP (23/24), MOS OTP (25/26),
 *                       charge switch off (28)
 * Discharge blocked by: cell UVP (1, until all >= UVP recovery 2),
 *                       discharge over-current (14 for 15 s, recovers 16 s
 *                       later), PB0 short circuit comparator (recovers 17 s
 *                       later), discharge OTP (21/22), MOS OTP, discharge
 *                       switch off (29)
 * Both blocked by:      no aux chip frame for 3 s (no current or
 *                       temperatures), a cell reading outside 600..4800 mV
 *
 * Power-off voltage (10): the lowest cell at or under it for 60 s while
 * the pack current is within +-1 A, and the board powers itself off (as
 * the original; a button press starts it again)
 *
 * Smart sleep (app switch "Smart Sleep", smart sleep voltage 0, smart
 * sleep time in hours): the lowest cell at or under the voltage with the
 * pack current under BOARD_CURRENT_MIN_MA (board.h) for that long, and
 * it powers off ~21 s later
 *
 * The comparators switch their MOSFET off in an interrupt (EXTI0 = PB0,
 * EXTI3 = PB3, falling edge), the task only times the recovery.
 *
 * A block always switches off and refuses "mos chg|dsg on". In auto mode
 * (on after reset, as the original) it switches on again by itself: charge
 * when allowed, discharge through precharge first (PRECHARGE_MS).
 *
 * Charge limit (not in the original): SOC, or the highest cell. Reaching <upper> sets
 * the charge switch (the app's) off, reaching <lower> sets it on (mV:
 * after 5 s over, 30 s under), once each: switched by hand between, it
 * stays. One kind at a time.
 *
 * Console: prot              faults and what they block
 *          prot auto on|off
 *          prot limit <upper %> <lower %> | prot limit mv <upper> <lower>
 *          prot limit off
 */

void protect_init();

/* Whether a block allows it now; why: the first fault, or null */
bool protect_charge_allowed(const char **why = nullptr);
bool protect_discharge_allowed(const char **why = nullptr);

/* No cell reading outside 600..4800 mV: the app's "cell count is not
 * equal to settings" alarm, and balancing waits for it */
bool protect_cells_ok();
/* Auto mode: the MOSFETs follow the switches (prot auto on|off) */
bool protect_auto();
/* System alarm bits from the hardware trips (frame 02 at 166): 7 charge
 * short current, 14 discharge short circuit, 24 SCP release failed */
uint32_t protect_alarms();
/* A short found outside the comparator ISR (the precharge's pulses):
 * discharge off, handled as a comparator trip (recovery, lockout) */
void protect_short_circuit();
/* The app's "Disable Temp. Sensor" switch: battery sensors left out (the
 * MOS one stays) */
bool protect_temps_bypassed();
/* Console: charge on|off, discharge on|off (the app's switches) */
void protect_switch_command(int argc, char **argv);

/* Diagnostics: busy waits in the comparator interrupts since start, and
 * the longest, us */
void protect_comparator_waits(uint32_t &count, uint32_t &max_us);

/* The charge limit's upper value: percent, or mV (the highest cell); 0:
 * not that kind, or no limit */
void protect_charge_limit(uint8_t &upper_pct, uint16_t &upper_mv);

/* The charge limit, set (the console's "prot limit", the JK extension
 * write): one kind at a time, saved in the EEPROM, acts at once. SOC:
 * 1 <= upper <= 100, lower < upper (%). Highest cell: LIMIT_MV_MIN <=
 * lower < upper <= LIMIT_MV_MAX (mV). false: out of range, or the EEPROM
 * write failed (protect_charge_limit_valid() tells which). Under hw_lock() */
#define LIMIT_MV_MIN 2000
#define LIMIT_MV_MAX 4500
enum : uint8_t { LIMIT_OFF = 0, LIMIT_SOC = 1, LIMIT_MV = 2 };
bool protect_charge_limit_valid(uint8_t kind, uint16_t upper, uint16_t lower);
bool protect_set_charge_limit(uint8_t kind, uint16_t upper, uint16_t lower);

/* The charge limit and where it stands: upper reached (at or over it now),
 * lower reached (and not left since), armed (charging was switched on
 * under the upper: it switches off there) */
struct ChargeLimitState
{
	uint8_t kind;			// LIMIT_*
	uint8_t upper_pct, lower_pct;
	uint16_t upper_mv, lower_mv;
	bool upper_reached, lower_reached, armed;
};
void protect_charge_limit_state(ChargeLimitState &st);

/* Counts each change of the charge / discharge switch (settings 28 / 29)
 * that protection sees: the charge limit's, the app's, the console's. The
 * JK app shows the switches from frame 01, so ble.cpp sends it again */
uint32_t protect_switch_changes();

/* Power off: protection stops switching the MOSFETs on (auto mode off) */
void protect_shutdown();

/* Smart sleep countdown, s (the app's "Time Enter Sleep"): the smart sleep
 * time while it isn't counting */
uint32_t protect_sleep_s();

/* Cell voltages of the last check (cell count from the EEPROM); returns
 * the count, 0 before the first check */
int protect_cells(uint16_t mv[BOARD_CELLS]);

/* Settings changed (JK app write): read them at the next check */
void protect_reload();

/* Status lines, for status */
void protect_status();

/* Console, under hw_lock() (console.cpp); "measure off" lets go of it while
 * it waits for the task */
void protect_command(int argc, char **argv);

#endif
