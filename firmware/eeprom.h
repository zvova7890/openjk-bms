#ifndef EEPROM_H
#define EEPROM_H

#include <stdint.h>

/*
 * I2C EEPROM on PB6 (SCL) / PB7 (SDA). It answers on 0x50..0x5f, the way a
 * part with 1 byte word addresses does: one I2C address per 256 byte block,
 * so 4K in all.
 *
 * Settings: u32 words from offset 1, index * 4 = the original's cfg
 * offset, no checksum (the original writes a changed word in place, BD6A
 * FUN_08002460, e.g. cell count: index 27 at 0x6d, 2..24).
 *
 * Console: eeprom   dumps all 16 blocks as lines "EE <offset> <32 bytes hex>"
 * (tools/eeprom-save.py turns them into a file), then which blocks are
 * empty (all ff) or the same as another block (aliasing: a smaller part).
 *          eeprom get <index>           one settings word
 *          eeprom set <index> <value>   write it, read back to check
 *          eeprom write <addr> <hex>    raw bytes, hex address 0..7ff, up
 *                                       to 16 bytes, read back; answers
 *                                       "EW <addr> ok|fail <why>"
 *                                       (tools/eeprom-restore.py)
 */
void eeprom_command(int argc, char **argv);

/* Reads n bytes at EEPROM address addr (0..0x7ff). false on no answer */
bool eeprom_read(uint16_t addr, uint8_t *buf, int n);
/* Writes n bytes at addr, a byte at a time (no page boundaries), waiting
 * out each write cycle. false on no answer */
bool eeprom_write(uint16_t addr, const uint8_t *buf, int n);

/* Settings word index, or def when unreadable or outside min..max
 * (compared as signed when is_signed). Call under hw_lock() (cells.h):
 * the bus is bit-banged and shared */
uint32_t eeprom_setting(int index, uint32_t def, uint32_t min, uint32_t max,
	bool is_signed = false);
/* The same, but false when the EEPROM didn't answer (v untouched): for
 * what mustn't fall back to its default then (the MOSFET switches). A
 * readable value outside min..max (blank: ff) still gives def */
bool eeprom_setting_read(int index, uint32_t def, uint32_t min, uint32_t max, bool is_signed,
	uint32_t &v);

#endif
