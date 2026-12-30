#ifndef RESETINFO_H
#define RESETINFO_H

#include <stdint.h>

/*
 * What a run leaves for the next one, in the backup registers BKP_DR2..10
 * (they survive a reset, unlike RAM, which the bootloader uses; BKP_DR1
 * is the update flag): a fault (handler, PC, CFSR), the protection
 * task's last step and pass, the short circuit comparator's interrupts.
 * A fault saves itself and resets at once, not waiting for the watchdog
 * (which only starts at 60 s up).
 */

namespace resetinfo
{
enum Step : uint8_t { IDLE = 1, SETTINGS, CELLS, CHECK, EVENTS };
}

/* At boot, after the reset cause: logs what the last run left after a
 * watchdog or fault reset, then starts a new record */
void resetinfo_boot(bool watchdog);

/* The last reset was the watchdog's or a fault's: the firmware hung or
 * crashed */
bool resetinfo_unexpected();

/* The protection task: where it is, and the time of its pass */
void resetinfo_step(uint8_t step);

/* The short circuit comparator's interrupt (EXTI0): one more, and when */
void resetinfo_scp_edge();

/* FreeRTOS's assert and stack overflow hook: saved, then a reset at once
 * (they used to stop the MCU until the watchdog) */
__attribute__((noreturn)) void resetinfo_assert(int line, uint32_t caller);
__attribute__((noreturn)) void resetinfo_stack_overflow(const char *task);

#endif
