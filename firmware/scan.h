#ifndef SCAN_H
#define SCAN_H

#include <stdint.h>

/*
 * Finds what the 74HC595 outputs do to the ADC pins: reads all ADC pins with
 * every output on alone, and with pairs also every two outputs together
 * (measuring a cell likely needs its top and bottom tap switched in).
 *
 * Pairs can connect two cells together: only without a battery, e.g. with a
 * current limited resistor ladder on the balance connector.
 *
 * Runs in the calling task, ends with all outputs 0 except the keep bits
 * (power hold, Bluetooth), which stay on throughout.
 */
void scan_run(bool pairs, uint32_t settle_ms);

/*
 * Each free MCU pin (no known job) in turn driven against its idle level,
 * with the 595 all 0 and each output alone; prints only rows that differ
 * from the reference. For an enable the 595 switching path may need.
 */
void scan_gpio(uint32_t settle_ms);

#endif
