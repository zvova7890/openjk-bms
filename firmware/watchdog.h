#ifndef WATCHDOG_H
#define WATCHDOG_H

#include "update.h"

/*
 * Independent watchdog (IWDG, on the LSI): resets the MCU when the
 * protection task stops feeding it for WATCHDOG_MS (a stuck task, an
 * interrupt that never ends). The bootloader starts it before the
 * application (26 s, update.h): fed from the first pass on. After
 * WATCHDOG_START_S the start counts as good (the bootloader's rescue
 * count is cleared) and the period becomes WATCHDOG_MS; with an older
 * bootloader that's where it starts. Once started it can't be stopped
 * (only a reset does); it stops while a debug probe holds the core. The
 * LSI is 30..60 kHz: the time is 0.7 to 1.3 of WATCHDOG_MS
 */
#define WATCHDOG_MS      10000
#define WATCHDOG_START_S BOOT_OK_S

/* The protection task, each pass (and while powered off): starts it once
 * due, then feeds it */
void watchdog_feed();

/* status: one line */
void watchdog_status();

#endif
