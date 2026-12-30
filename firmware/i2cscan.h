#ifndef I2CSCAN_H
#define I2CSCAN_H

/*
 * Console command: looks for I2C devices with a software (bit-banged) bus.
 * Per address only start, address + write, stop: nothing is read or written.
 *
 *   i2cscan              PB6/PB7, PB8/PB9, PB10/PB11, both ways round
 *   i2cscan <scl> <sda>  any pair, e.g. i2cscan PA9 PA10
 *
 * The pins are open drain while scanning (only pulled low, never driven
 * high) and floating inputs again afterwards.
 */
void i2cscan_command(int argc, char **argv);

/* pin <name> <0|1|in|up|down>: drive or release one pin without a known job */
void pin_command(int argc, char **argv);

#endif
