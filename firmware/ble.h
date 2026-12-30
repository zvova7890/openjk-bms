#ifndef BLE_H
#define BLE_H

/* Answers the JK app through the BK3432, see jk_protocol.h */
void ble_start();

/* Bluetooth module power (595 bit 4, board.h): off for powersave. The
 * link drops; the task forgets its client (no cell info streaming) */
void ble_set_power(bool on);
bool ble_powered();

/* The device name changed (RS485): the module renamed once no phone is
 * connected */
void ble_name_changed();

#endif
