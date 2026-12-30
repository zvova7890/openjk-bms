#ifndef SLEEP_H
#define SLEEP_H

/*
 * CPU sleep when idle: a build option, off by default (development: SWD
 * attaches any time). "make SLEEP=1" for the board in use: FreeRTOS's idle
 * task then sleeps the CPU in WFI until the next interrupt, the 1 ms tick
 * at the latest. Sleep mode, not stop: the clocks and every peripheral run
 * on (UART, ADC, timers, the comparators), only the core waits.
 *
 * The probe may not attach while the core sleeps: "make bmp BMP_RST=1"
 * connects under reset.
 */

/* The "CPU" status line: on or off, and asleep how much of the time
 * since the last call */
void sleep_status();

#endif
