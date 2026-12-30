#ifndef BUTTON_H
#define BUTTON_H

/* Power button on PA1 (board.h):
 * - a short press toggles powersave: the Bluetooth module off (one low
 *   beep) / on again (two short beeps)
 * - held 3 s (POWEROFF_HOLD_MS, button.cpp): power off, beep, the board
 *   goes off on release */
void button_start();

/* MOSFETs off, beep, release the power hold. If the MCU keeps running
 * (debug probe power), the next press resets it. why: the system log's
 * event (syslog.h ev::), 0 none; the run clock is saved in any case. Not
 * under hw_lock() */
void power_off(uint8_t why);

bool button_pressed();

#endif
