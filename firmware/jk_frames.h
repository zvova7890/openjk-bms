#ifndef JK_FRAMES_H
#define JK_FRAMES_H

#include <stdint.h>

/*
 * The app's frames from the board's state (jk_protocol.h builds them):
 * one place for Bluetooth and RS485, both the Bluetooth task's. They take
 * the EEPROM's lock (hw_lock) to read the settings: not under hw_lock().
 * f: jk::FRAME_LEN bytes
 */
/* Frame 01, the settings read from the EEPROM again */
void jk_frame_settings(uint8_t *f, uint8_t counter);
/* Frame 02 */
void jk_frame_cell_info(uint8_t *f, uint8_t counter);
/* Frame 03, the device info read from the EEPROM */
void jk_frame_device_info(uint8_t *f, uint8_t counter);
/* The device name (16 bytes, not terminated), read from the EEPROM now */
void jk_frames_device_name(char *name);
/* After a write: the settings kept for frame 02 read again now */
void jk_frames_reread();

#endif
