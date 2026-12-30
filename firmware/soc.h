#ifndef SOC_H
#define SOC_H

#include <stdint.h>

/*
 * State of charge by charge counting. The protection task feeds it every
 * check (500 ms): the pack current (aux chip, calib.h) adds up against
 * the nominal capacity (setting 31).
 *
 * - start: the value saved in the EEPROM; without one, from the average
 *   cell, linear between the SOC 0 % (setting 7) and 100 % (6) voltages
 * - full: the highest cell at or over setting 6 for 2 s, not discharging
 * - empty: the lowest cell at or under setting 7 for 2 s, not charging
 * - saved: EEPROM 0x3b0 (0x5a, u32 uAh, sum of the 4 bytes) every 1 % of
 *   change, at full / empty and at power off
 *
 * Counting errors (the current reads in ~77 mA counts) only build up
 * until the next full or empty.
 *
 * - full capacity: the nominal one until learned, as the original
 *   (FUN_080135f0): after an empty, the charge that comes in until full
 *   (within 24 h) becomes it, at most the nominal; EEPROM 0x3c4. Writing
 *   the nominal capacity (setting 31) resets it to nominal and the SOC to
 *   the voltage estimate, as the original; so does a cell count change
 *   (not in the original). The SOC % and the app's capacity use it
 * - full / empty once per reaching it; again after the original's re-arm
 *   (highest under 90 % of the 100 % voltage or SOC under 99 %; lowest
 *   over 105 % of the 0 % voltage)
 * - the board's own use, not through the shunt: SELF mW over the pack
 *   voltage, counted out (600 mW, 200 mW with Bluetooth off by default;
 *   "soc self", EEPROM 0x3ca). Not in the cycle count
 *
 * Cycles: the charge discharged, added up over the pack's life (cycle
 * capacity, mAh); a cycle is one nominal capacity of it. Saved with the
 * SOC at 0x3b6: 0x5a, u32 mAh, sum of the 4 bytes.
 */

/* From the protection task's settings read, under hw_lock() */
void soc_settings(uint32_t capacity_mah, uint32_t soc0_mv, uint32_t soc100_mv);

/* From the protection task's check. valid: cells read fine */
void soc_update(bool valid, uint32_t min_mv, uint32_t max_mv, uint32_t avg_mv, uint32_t pack_mv);

/* Start over from voltage (the cell count changed) */
void soc_reset(const char *why);

/* Console: soc | soc self <mW> <mW powersave> | soc capacity reset */
void soc_command(int argc, char **argv);

bool soc_save_due();
/* Saves to the EEPROM when due (or now with force). Under hw_lock() */
void soc_save(bool force = false);

/* Percent (rounded to the nearest) and remaining mAh. false before the
 * first update */
bool soc_get(uint8_t &pct, uint32_t &remaining_mah, uint32_t &capacity_mah);

/* Time to a level at the current of the last minute or so (averaged: the
 * aux chip's steps and flicker), the board's own use counted in. ma > 0:
 * charging, minutes until to_pct (0: there); ma < 0: until empty. false:
 * no SOC, or under SOC_ETA_MIN_MA either way (idle) */
#define SOC_ETA_MIN_MA 100
bool soc_eta(uint8_t to_pct, int32_t &ma, uint32_t &minutes);

/* Cycle capacity (mAh discharged in all) and the cycles it makes */
void soc_cycles(uint32_t &cycles, uint32_t &cycle_mah);

/* How it got its value: "counting", "from voltage", "saved", ... */
const char *soc_source();

#endif
