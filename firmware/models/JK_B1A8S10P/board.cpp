/*
 * JK_B1A8S10P: what this board does its own way (the interfaces: their
 * headers, e.g. precharge.h). JK_BD4A8S4P's, not checked on this board:
 * the read-only build (model.mk) never precharges.
 */

#include "precharge.h"


/* Precharge: no precharge circuit on this board, so the discharge
 * MOSFETs are pulsed. The gate lags the pin ~13 us, rises and falls in
 * ~5 us to ~11 V; under ~20 us nothing conducts. 30 us every 2 ms for 5 s
 * took an idle car inverter's input to 29.6 V of 30.4 V, no comparator
 * trips, no MOS heating (scope and meter, 2026-11-29); the clamp meter
 * read 0.3 A on average, the inverter's own draw */
#define PULSE_US 30
#define GAP_MS   2

const char *const BOARD_PRECHARGE = "pulse 30 us every 2 ms";

const char *board_precharge(uint32_t ms)
{
	return precharge_pulses(ms, PULSE_US, GAP_MS);
}
