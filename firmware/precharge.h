#ifndef PRECHARGE_H
#define PRECHARGE_H

#include <stdint.h>

/*
 * Discharge switch-on with precharge, for the discharge precharge time
 * (setting 67, the app's "Dischrg. Pre. Chrg. T"; 0: straight on). How:
 * the board's board_precharge() (models/<model>/board.cpp), from the
 * building blocks below. Then the MOSFETs on, unless it said why not.
 *
 * Runs in its own task: protection goes on meanwhile and aborts it when a
 * fault blocks discharge.
 */

void precharge_init();

/* Starts it (for ms; 0: on at once, from the task). False if running */
bool precharge_start(uint32_t ms, const char *who);
void precharge_abort();
bool precharge_running();

/* Console: progress */
void precharge_status();


/* The board's method: precharge for ms; nullptr when done (the MOSFETs
 * then go on), else why not. BOARD_PRECHARGE: what it does, for the log */
const char *board_precharge(uint32_t ms);
extern const char *const BOARD_PRECHARGE;

/* Building blocks, for board_precharge() */

/* No precharge circuit: the discharge MOSFETs pulsed (pulse_us on,
 * gap_ms apart) for ms, filling the load's capacitors a little each
 * time; on right after the last one. A pulse that trips the short circuit
 * comparator is cut; if it stays low, or the last PRECHARGE_PULSE_FAIL
 * pulses all trip, it's a short: protect.cpp's short circuit handling
 * takes over */
#define PRECHARGE_PULSE_FAIL 20
const char *precharge_pulses(uint32_t ms, uint32_t pulse_us, uint32_t gap_ms);

/* A precharge resistor (595 bit 1) on for ms */
const char *precharge_resistor(uint32_t ms);

#endif
