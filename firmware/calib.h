#ifndef CALIB_H
#define CALIB_H

/*
 * Calibration, as the original firmware keeps it (BD6A24S8P FUN_080055b4,
 * the app's voltage calibration in FUN_08002460):
 *
 * - cell voltage: one float, the ADC reference in volts. EEPROM 0x24a =
 *   0x5a marker, 0x24b..0x24e = float. Valid 2.95..3.05, default 3.0
 *   (the board's range, board.h: JK_B1A8S10P 2.35..2.55, 2.447).
 *   cell mV = raw * 1.68 (JK_B1A8S10P 2.5) * vref / 4096 * 1000 (minus I * wire resistance,
 *   not done yet: no current measurement)
 * - calibrating: the measured pack voltage V, vref *= V / sum of cells,
 *   refused outside the range; saved to the EEPROM (app command 0x64)
 *
 * Current (app command 0x67, the measured current while it flows): a
 * factor per direction, 10000 = 1.0, on the aux chip's aux_counts_ma()
 * (JK_B1A8S10P: on V21.02's scale and factory block, calib.cpp).
 * factor = measured mA * 10000 / aux_counts_ma(raw counts), 0.5..2.0
 * (the original: 0.8..1.2, but its BD6A scale; discharge isn't measured
 * here yet). At least CAL_MIN_COUNTS counts flowing: a count is 77 mA.
 * The original keeps a low and a high range factor per direction at
 * EEPROM 0x250; this board's V15 block there has another layout, so this one
 * is at 0x380: 0x5a, u16 charge, u16 discharge, sum of the 4 bytes.
 *
 * Console: cal                  show
 *          cal <total_mV>       calibrate to a measured pack voltage, saved
 *          cal current <mA>     calibrate to a measured current (flowing
 *                               now, either direction), saved
 *          cal factor charge|discharge <f>   set a factor (10000 = 1.0),
 *                               saved; from tools/jk-cal-current.py
 *          cal table [...]      counts -> mA tables per direction
 *                               (tools/jk-cal-current.py): charge|
 *                               discharge clear, add <counts x 10> <mA>,
 *                               save, off; edit (start from the points in
 *                               use), del <counts x 10>, copy (from the
 *                               other direction)
 *          cal share off|charge|discharge   that table for both directions
 *          cal reset            reload both from the EEPROM
 */

#include <stdint.h>

#define CAL_MIN_COUNTS 10

float calib_vref();
/* Where vref came from: EEPROM, default, calibrated */
const char *calib_source();

/* Current factors, 10000 = 1.0 */
uint16_t calib_current_factor(bool charge);
/* Reads the current factors from the EEPROM. Under hw_lock() */
void calib_load_current();

/* The calibrations; under hw_lock(). false with why set when refused */
bool calib_pack_mv(uint32_t measured_mv, const char *&why);
bool calib_current_ma(uint32_t measured_ma, const char *&why);
/* Sets a direction's factor (10000 = 1.0), saved; tools/jk-cal-current.py */
bool calib_current_factor_set(bool charge, uint32_t f, const char *&why);

/* Aux chip counts to mA for a direction: the current table when there is
 * one (cal table, EEPROM 0x400 / 0x480), else aux_counts_ma() times the
 * factor. RAM only: safe anywhere */
uint32_t calib_counts_ma(bool charge, uint32_t raw);
/* Reads the tables once. Under hw_lock() */
void calib_load_tables();

/*
 * The tables for an app (docs/protocol.md, frame 0x12). Editing goes
 * through one staged copy, shared with the console: begin, points, save;
 * nothing changes in use until the save. All under hw_lock(); false with
 * why when refused
 */
#define CAL_TABLE_MAX 16
struct CalPoint
{
	uint16_t c10;		// counts x 10
	uint32_t ma;
};
enum : uint8_t {
	CAL_SRC_FACTOR,		// no table: the factor
	CAL_SRC_FACTORY,	// flash
	CAL_SRC_USER,		// EEPROM
	CAL_SRC_OTHER,		// from the other direction (shared)
};
/* A direction's points in use and where they're from; how many */
int calib_table_get(bool charge, CalPoint p[CAL_TABLE_MAX], uint8_t &src);
bool calib_table_user(bool charge);	// has a user table, in use or not
bool calib_table_factory(bool charge);	// has a factory one (flash), in use or not
/* JK's own factory correction of the current is there and used (EEPROM
 * 0x24f; 100 A board, else never) */
bool calib_jk_factory();
/* The scale built into the firmware is a measured one (aux_counts_ma(),
 * the 40 A board), not only the original's nominal mA per count */
bool calib_builtin();
/* 0: own tables, 1: the charge one for both, 2: the discharge one. The
 * other direction's mA are scaled by calib_ratio() */
uint8_t calib_share();
bool calib_share_set(uint32_t share, const char *&why);
/* Discharge mA per charge mA at the same counts, on the board's scale,
 * 10000 = 1.0 */
uint32_t calib_ratio();
void calib_edit_begin(bool charge, bool empty);
bool calib_edit_point(uint32_t c10, uint32_t ma, const char *&why);	// adds or replaces
bool calib_edit_delete(uint32_t c10, const char *&why);
bool calib_edit_save(bool charge, const char *&why);	// charge: as begun
bool calib_table_off(bool charge, const char *&why);	// the user table
/* The other direction's points in use, scaled, as this one's user table */
bool calib_table_copy(bool to_charge, const char *&why);

void cal_command(int argc, char **argv);

#endif
