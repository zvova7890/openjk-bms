#ifndef JK_WRITE_H
#define JK_WRITE_H

#include "jk_protocol.h"

/*
 * Writes from the JK app, as the original's handler does them (BD6A24S8P
 * V19.04 FUN_08002460, docs/protocol.md):
 *
 * - 0x01..0x22: setting code - 1 (docs/settings.md), with the original's
 *   range and order checks, against the settings now in the EEPROM. Cell
 *   count at most this board's 8
 * - 0x23: wire resistance, cell index in data byte 4; 0x24: device address
 * - 0x27..0x34: single bits of the switch word (EEPROM 0x115), 0xbe all
 * - 0x39: smart sleep time, hours
 * - text into the device info block (EEPROM 0x126..): 0x9b device name,
 *   0x9c Bluetooth password, 0x9e first-on date (only while "000000"),
 *   0x9f user data, 0xa0 settings password, 0xa2 user data 2
 * - 0x64 voltage calibration (measured pack mV), 0x67 current calibration
 *   (measured mA, while it flows): calib.h
 * - 0x6c clock sync: taken (no clock here yet)
 *
 * Returns the acknowledgement result (jk::ACK_*). Takes hw_lock() itself.
 * changed: what to read again (bit 0 settings, bit 1 device info)
 */
enum : uint8_t {
	JK_CHANGED_SETTINGS = 1,
	JK_CHANGED_DEVICE_INFO = 2,
};
uint8_t jk_write(const jk::Command &cmd, uint8_t &changed);

/*
 * The app's settings import (.jkcfg, docs/protocol.md), a whole 300-byte
 * frame with a valid checksum, as the original (V21.02 0x08003fac):
 *
 * - 07, device info: taken when its model is this board's (the original
 *   also wants its own software version: not here, a file from the stock
 *   firmware comes in). Its Bluetooth password, settings password and the
 *   two user data fields are kept, never the name or serial
 * - 04, settings: only within JK_IMPORT_WINDOW_MS of an accepted 07. Every
 *   app setting in range and order (as the app's own writes, against the
 *   file's values), wire resistances and address in range; then the whole
 *   block 1..0x124 is written, as the original does
 *
 * Returns the acknowledgement result. Takes hw_lock() itself
 */
#define JK_IMPORT_WINDOW_MS 3000
uint8_t jk_import(const uint8_t *frame, uint8_t &changed);

/* EEPROM: device info block, the device info frame from byte 6 */
#define JK_DEVINFO_MARKER 0x125
#define JK_DEVINFO_ADDR   0x126
#define JK_DEVINFO_LEN    0x124

#endif
