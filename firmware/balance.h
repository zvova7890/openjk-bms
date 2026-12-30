#ifndef BALANCE_H
#define BALANCE_H

#include <stdint.h>

/*
 * Active balancer, from the original firmware (BD6A24S8P SampleBalance:
 * sample_cells calls FUN_0800c56e on the highest cell and FUN_0800c738 on
 * the lowest while each is selected, FUN_0800c130/c2e4 at start).
 *
 * A supercapacitor shuttle on the same tap switches as the measurement:
 * - select the cell (polarity + taps, as for measuring) and 595 bit 8
 *   (chip 1 Q0) connects the converter
 * - DRAW, from the cell into the capacitor: PWM on PA7 (TIM3_CH2, 300 kHz),
 *   duty up to 95 %. Used on the highest cell
 * - PUSH, from the capacitor into the cell: PWM on PA8 (TIM1_CH1, 120
 *   kHz as the original), duty up to 80 %. Used on the lowest cell
 * - current: PA6 (ADC), mV over the reading before the burst (raw * 3000 /
 *   4096). The original compares it with setting 18 as is; here setting 18
 *   is real cell mA, turned into PA6 mV (inverse of balance_real_ma). Draw
 *   reads negative, push positive; the control uses the magnitude
 * - control, every 10 ms: start at 5 %, +1 % (original 20 %, +5 %) while under the current
 *   limit; over it, -1 % (and +1 % steps from then on), never under 5 %.
 *   A burst lasts 1 s. At full duty with under half the limit for 11 steps
 *   the capacitor is full (draw) or empty (push): the original then
 *   switches to the other direction. A push stops below -500 mA, anything
 *   stops over 1300 (PA6 mV). Setting 18 is used up to 1000
 *
 * Push interlock (hardware): a 3PEAK 393 comparator, channel B, has the
 * capacitor on IN- (pin 6) and a ~920 mV reference on IN+ (pin 5). Under
 * that its open-collector output lets go, a pull-up turns on a SOT-23 that
 * clamps the TPM27524 driver's INB (pin 4, PA8 through 1k) low: no push
 * below ~0.92 V on the capacitor. PA7 (draw) goes to INA unclamped.
 * A push on an emptied capacitor then reads 0 mA and ends "capacitor
 * empty", which is how a cycle knows to draw again.
 *
 * As the original, software never limits the capacitor voltage: draw
 * until "full", push until "empty" (the interlock), one direction at a
 * time in 1 s slices, with the duty and saturation count kept across
 * slices and reset after each switch. The upper limit has to come from the
 * hardware (393 channel A, untraced).
 *
 * On this board (BD4A8S4P): 0.4 A limit, 2.7 V 10 F capacitor. 0.7 ->
 * 0.92 V takes ~5.5 s of draw, so short bursts never pushed. Measured:
 * 60 s draw at 400 mA (PA6) took the capacitor 0.7 -> 2.1 V, 30 s push at
 * 400 mA 2.1 -> 1.6 V: PA6 isn't the capacitor current.
 *
 * Console: bal [status]             balancer state (also in "status")
 *          bal start [s] [cells]      balance in the background, s seconds
 *                                     (0 or none: until stopped); [cells]
 *                                     overrides the EEPROM cell count
 *          bal stop
 *          bal force [stop]           balance whatever the settings say
 *                                     (balance_force)
 *          bal draw|push <cell> [ms] [limit] [hold]   one burst, with a
 *                                     trace (not while balancing)
 *          bal extra <hex>            experiment: more 595 bits in bursts
 *   Balancing only while the EEPROM settings allow it, as the original:
 *   balancer switch (30) on, highest >= start voltage (33), lowest < cell
 *   OVP (3), and the spread of the cells' averages (balance_pick.h, not
 *   the original's one reading): from the trigger (5) on, until under
 *   the trigger - 2 mV (at least 2), checked at rest; over the first cell count
 *   (27) cells; and, as the original, no abnormal wire and no cell
 *   reading outside 600..4800 mV. Current limit: max balance current (18). Read again
 *   every 5 s while running: "eeprom set" applies to a running balance
 *   "hold": no full/empty stop (still current limited), to measure pins
 *   cell 1..8, ms 10..60000 (1000), limit 50 mA..the EEPROM max
 * Refuses unless the cell reads 2500..4300 mV: real cells, not the ladder.
 */

void balance_init();
void balance_command(int argc, char **argv);
/* Status lines (status, bal status); call under hw_lock() */
void balance_status();
bool balance_running();

/*
 * Not in the original: when balancing may run, by the pack current (aux.h). The pack is
 * charging over +idle_ma, discharging under -idle_ma, and idle once
 * within them for settle_s (settling meanwhile: the cells relax). The
 * balancer runs in the states set in `when`; BAL_WHEN_ALL (the default)
 * checks no current at all, as the original. Without a current reading
 * (no aux frame) any other mode blocks. EEPROM 0x3e0: 0x5a, when,
 * u16 idle mA, u16 settle s, sum of the 5 bytes.
 * Console: bal mode [all | c i d letters] | bal idle <mA> [settle s]
 */
enum : uint8_t {
	BAL_WHEN_CHARGE = 1,
	BAL_WHEN_IDLE = 2,
	BAL_WHEN_DISCHARGE = 4,
	BAL_WHEN_ALL = 7,
};
enum : uint8_t {
	PACK_UNKNOWN = 0,	// no current reading
	PACK_CHARGING = 1,
	PACK_IDLE = 2,
	PACK_DISCHARGING = 3,
	PACK_SETTLING = 4,	// within the idle current, not for settle_s yet
};
#define BAL_IDLE_MA_MIN      100
#define BAL_IDLE_MA_MAX      50000
#define BAL_IDLE_MA_DEFAULT  1000
#define BAL_SETTLE_S_MAX     36000
#define BAL_SETTLE_S_DEFAULT 600
struct BalanceMode
{
	uint8_t when;		// BAL_WHEN_* bits, 1..7
	uint16_t idle_ma;
	uint16_t settle_s;
};
bool balance_mode_valid(const BalanceMode &m);
/* Saves it (EEPROM), acts from the next slice; under hw_lock() */
bool balance_set_mode(const BalanceMode &m);
/* The mode and the pack state (PACK_*) as the balancer sees it */
void balance_mode(BalanceMode &m, uint8_t &pack);
/*
 * Not in the original: balance now, whatever the balancer switch, the start voltage, the
 * trigger and the mode say. Until the cells are level within the readings'
 * noise (checked at rest, as always), balance_force(false), "bal stop", or
 * faults in a row; then by the settings again. Not saved: a restart
 * forgets it. What protects the cells still holds it back meanwhile
 * (FORCE_WAIT_*), and the current limit stays setting 18.
 */
enum : uint8_t {
	FORCE_WAIT_NONE = 0,	// balancing (or checking at rest)
	FORCE_WAIT_AVERAGING = 1,	// the first readings
	FORCE_WAIT_CELLS = 2,	// a cell reading is invalid
	FORCE_WAIT_WIRE = 3,	// wire resistance abnormal
	FORCE_WAIT_OVP = 4,	// even the lowest cell is at the OVP
	FORCE_WAIT_UVP = 5,	// even the highest cell is at the UVP
	FORCE_WAIT_FAULT = 6,	// a pause after a fault
};
enum : uint8_t {
	FORCE_END_NONE = 0,	// not forced since the start
	FORCE_END_BALANCED = 1,
	FORCE_END_STOPPED = 2,
	FORCE_END_FAULTS = 3,
};
/* Under hw_lock(); false and why: it can't start */
bool balance_force(bool on, const char *&why);
/* on: forced now, wait: FORCE_WAIT_*; ended: how the last one ended */
void balance_force_state(bool &on, uint8_t &wait, uint8_t &ended);
/* For the JK app: 0 idle, 1 pushing into a cell, 2 drawing from one;
 * ma = mean PA6 current of the last slice; draw / push = the cells it
 * draws from (highest) and pushes into (lowest), from 1, 0 while idle */
int balance_action(int &ma, uint8_t &draw, uint8_t &push);
/* Real cell wire current, mA, from PA6 mV (stock's balance "mA") */
int balance_real_ma(int pa6_mv);

/* Wire resistance scan (see balance.cpp): at power-up, on "wire scan",
 * after the cell readings or the cell count come right again, and every
 * 30 min while a bad wire blocks balancing.
 * Last results, real mOhm; abnormal bit n: not measured or judged bad
 * (wire_judge: the original's rule, again every 5 s with the cells'
 * average). An abnormal wire blocks balancing. false before the first
 * scan finished */
#include "cells.h"
bool balance_wire(uint16_t mohm[BOARD_CELLS], uint32_t &abnormal);
void wire_command(int argc, char **argv);
void balance_wire_rescan();

#endif
