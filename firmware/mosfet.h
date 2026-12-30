#ifndef MOSFET_H
#define MOSFET_H

/*
 * Power path, from the original firmware (BD6A24S8P tasks MosCtrlC and
 * MosCtrlD and their helpers):
 *
 * - charge MOSFETs:    PA12, high = on
 * - discharge MOSFETs: PB5, LOW = on
 * - precharge:         595 bit 1 (chip 0 Q1). The original turns it on for
 *                      the precharge time before the discharge MOSFETs
 * - heater:            595 bit 2 and PC15 high, both together
 * - PB0: discharge short circuit comparator, low = tripped (the original
 *        turns discharge off when it stays low for the SCP delay)
 * - PB3: charge overcurrent comparator, low = tripped
 *
 * Everything starts off. Nothing here turns on by itself: protect.cpp
 * switches off on faults (and on again in auto mode); "mos ... on" is
 * refused while protection blocks it.
 *
 * Console: mos                      status
 *          mos chg|dsg|pre|heat on|off   (dsg on: through the precharge,
 *                                   precharge.h)
 *          mos off                  all off
 *          mos pulse <us> [count] [gap_us]
 *                                   discharge MOSFETs on for us (1..50)
 *                                   with interrupts off, count times
 *                                   (1..60000, 1), gap_us apart (20..
 *                                   100000, 1000), 30 s in all at most
 *                                   (protection waits meanwhile): testing
 *                                   pulsed precharge. Each pulse ends at
 *                                   once if the short circuit comparator
 *                                   trips (not counted as a short).
 *                                   Needs prot auto off and dsg off
 */

void mosfet_init();

void mosfet_charge(bool on);
void mosfet_discharge(bool on);
void mosfet_precharge(bool on);
void mosfet_heater(bool on);
void mosfet_all_off();

struct MosState
{
	bool charge, discharge, precharge, heater;
	bool short_circuit, charge_overcurrent;	// comparators tripped
};
MosState mosfet_state();

/* One discharge pulse of us (the MOSFETs off before and after), interrupts
 * off, the short circuit comparator watched through it and TAIL_US after
 * (the gate lags); its edge is forgotten, not a short. mos pulse and the
 * precharge (precharge.h) */
struct PulseResult
{
	uint32_t trip;		// CPU cycles from the start to the comparator low; 0: never
	bool during;		// while the pin was still on (the pulse cut there)
};
PulseResult mosfet_pulse(uint32_t us);

void mos_command(int argc, char **argv);

#endif
