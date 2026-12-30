#ifndef SYSLOG_H
#define SYSLOG_H

/*
 * The JK app's system log (command 0xa1, frame 05), as the original 15.41
 * (FUN_08005508): a ring of 50 records in the EEPROM, 5 bytes each, a u32
 * time (the run clock below, s) and a u8 event code. Header at 0x256
 * (JK_B1A8S10P: 0x500, board.h; its 0x256 is the current calibration): u32
 * records written in all, u8 slot of the newest ((count - 1) % 50, or the
 * app calls the log invalid); records after it. Frame 05 is these 255
 * bytes as they are.
 *
 * The app lists the records newest first as "Before [now - time] -
 * [name]", now being frame 02's run time, and shows nothing at all once a
 * record is newer than now. So the run clock never goes back: seconds of
 * running in all, kept in the device info block ("total run time", EEPROM
 * 0x146, frame 03 byte 38). At start the saved value, or the newest
 * record's time if that's later; saved again every hour and at power off.
 * The power-on count (0x14a, frame 03 byte 42) goes up by one each start.
 *
 * The codes are the original's, so the app names them: ev:: below, from
 * its calls of FUN_08005508. Per cell ones add the cell (0 based).
 *
 * All but syslog_run_s() / the clock: under hw_lock() (the EEPROM bus).
 *
 * Console: syslog   the records, newest first
 */

#include <stdint.h>

#include "board.h"

/* Where the log is in the EEPROM: a board can have its own (board.h) */
#ifndef BOARD_SYSLOG_ADDR
#define BOARD_SYSLOG_ADDR 0x256
#endif

namespace ev
{
constexpr uint8_t POWER_ON = 0x01;
constexpr uint8_t POWEROFF_LOW = 0x02;		// power-off voltage held 60 s
constexpr uint8_t CHG_SWITCH_OFF = 0x03, CHG_SWITCH_ON = 0x04;
constexpr uint8_t DSG_SWITCH_OFF = 0x05, DSG_SWITCH_ON = 0x06;
constexpr uint8_t MOS_OT = 0x0b, MOS_OT_END = 0x0c;
constexpr uint8_t AUX_LOST = 0x0f, AUX_BACK = 0x10;	// coprocessor (aux chip) frames
constexpr uint8_t CELL_OVP_END = 0x12;
constexpr uint8_t CHG_OC = 0x15, CHG_OC_END = 0x16;
constexpr uint8_t CHG_SC = 0x17, CHG_SC_END = 0x18;	// charge comparator
constexpr uint8_t CHG_OT = 0x19, CHG_OT_END = 0x1a;
constexpr uint8_t CHG_UT = 0x1b, CHG_UT_END = 0x1c;
constexpr uint8_t CELL_UVP_END = 0x1e;
constexpr uint8_t DSG_OC = 0x21, DSG_OC_END = 0x22;
constexpr uint8_t SCP = 0x23, SCP_END = 0x24;
constexpr uint8_t DSG_OT = 0x25, DSG_OT_END = 0x26;
constexpr uint8_t POWEROFF_CMD = 0x2c;		// a command (here: the console)
constexpr uint8_t POWEROFF_BUTTON = 0x2d;
constexpr uint8_t SMART_SLEEP = 0x38;
constexpr uint8_t CHG_MOS_BAD = 0x39, DSG_MOS_BAD = 0x3a;
constexpr uint8_t SCP_LOCKED = 0x42;		// SCP release failed
constexpr uint8_t PRESET = 0x43;		// + 0..2: app commands 0x68..0x6a
constexpr uint8_t CELL_OVP = 0x64;		// + cell
constexpr uint8_t CELL_UVP = 0xc8;		// + cell
}

constexpr int SYSLOG_RECORDS = 50;
constexpr int SYSLOG_FRAME = 5 + SYSLOG_RECORDS * 5;	// frame 05's 255 bytes

/* Reads the log and the run clock, counts this start and logs POWER_ON.
 * Once; the first event does it too */
void syslog_start();
void syslog_event(uint8_t code);
/* The 255 bytes of frame 05 */
bool syslog_read(uint8_t out[SYSLOG_FRAME]);
/* The run clock saved again, if an hour went by (now: in any case) */
void syslog_save_clock(bool now = false);
/* An hour went by since (no lock) */
bool syslog_clock_due();

/* Run clock, s (no lock) */
uint32_t syslog_run_s();
uint32_t syslog_power_ons();

/* The app's clock (command 0x6c, seconds since 2020-01-01; it sends it on
 * every connection): kept from then on, in RAM. false: not set since the
 * start */
void clock_set(uint32_t s2020);
bool clock_get(uint32_t &s2020);

void syslog_command(int argc, char **argv);

#endif
