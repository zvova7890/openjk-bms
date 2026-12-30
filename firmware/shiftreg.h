#ifndef SHIFTREG_H
#define SHIFTREG_H

#include <stdint.h>

/*
 * Three chained 74HC595, 24 outputs; the bits are the board's (board.h,
 * docs/hardware.md): power hold, precharge, heater, Bluetooth power, cell
 * measurement (polarity, taps, precheck / measure mode), the balancer.
 * The keep bits (power hold, Bluetooth power, precharge / heater while on)
 * go into every write; the rest is the caller's value. Bits 3, 5 and 20..23
 * aren't known to do anything and stay 0 (taps: 11..19, 8 cells).
 *
 * The outputs are enabled at boot and must stay enabled: OE high lets the
 * power hold go, the board switches off unless the button is held.
 *
 * Bit n = chip n / 8, output Qn % 8; chip 0 is the one fed from PB12.
 */

#define SHIFTREG_BITS 24

void shiftreg_init();

/* Shifts the value (plus the keep bits) in and latches it, OE unchanged */
void shiftreg_write(uint32_t value);
uint32_t shiftreg_value();

/* Bits always set in every write, e.g. one powering the Bluetooth module */
void shiftreg_set_keep(uint32_t bits);
uint32_t shiftreg_keep();

/* OE: true = outputs drive their latched levels, false = high impedance,
 * which also releases the power hold: power off */
void shiftreg_enable(bool on);
bool shiftreg_enabled();

#endif
