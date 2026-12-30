#ifndef FAKES_H
#define FAKES_H

/*
 * Host tests: stand-ins for the hardware modules (mosfet, aux, cells, the
 * EEPROM, log, ...). Tests set their inputs and read back what the
 * firmware did.
 */

#include <stdint.h>
#include <functional>
#include <string>
#include <vector>

#include "aux.h"
#include "cells.h"
#include "mosfet.h"

namespace fake
{

/* The last reset was the watchdog's or a fault's (resetinfo.h) */
extern bool unexpected_reset;

/* MOSFETs: every change, in order */
struct MosEvent
{
	uint32_t t;
	char what;	// 'c' charge, 'd' discharge, 'p' precharge, 'h' heater
	bool on;
};
extern std::vector<MosEvent> mos_events;
extern MosState mos;

/* mosfet_pulse(): what each pulse does (default: nothing trips) */
extern std::function<PulseResult(uint32_t us)> pulse_model;
extern uint32_t pulses;

/* Aux chip: the current (mA, + charging), temperatures (0.1 C) */
extern bool aux_ok;
extern int32_t current_ma;
/* soc_get(): the SOC in %, < 0 none */
extern int soc_pct;
/* The EEPROM doesn't answer reads / writes */
extern bool eeprom_read_fail, eeprom_write_fail;
/* hw_lock(): which task holds it, -1 none */
extern int lock_owner;
/* soc_reset() calls */
extern int soc_resets;
extern int16_t temps[AUX_NTC];

/* Cells, mV */
extern uint32_t cell_mv[BOARD_CELLS];
extern bool cells_on;		// the measurement circuit (PA11)

/* The EEPROM image; settings words at 1 + 4n */
extern uint8_t eeprom[2048];
void set_setting(int n, uint32_t v);
uint32_t get_setting(int n);
void set_switch_word(uint16_t w);

/* Everything as on a healthy board: settings at their defaults, 8 cells
 * at 3.3 V, no current, 25 C, comparators high */
void defaults();

/* The log: lines with their time */
struct LogLine
{
	uint32_t t;
	std::string text;
};
extern std::vector<LogLine> log;
int log_find(const char *text, int from = 0);	// line index, -1: none
int log_count(const char *text);
void log_dump();

/* Shift register power hold (button.cpp's power_off) */
extern bool shiftreg_on;

}

#endif
