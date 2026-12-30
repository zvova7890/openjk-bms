#ifndef JK_PROTOCOL_H
#define JK_PROTOCOL_H

#include <stdint.h>

/*
 * JK BMS Bluetooth protocol, JK02_32S variant, BMS side. Layout from
 * ~/Sources/jkmonitor (src/core/jkprotocol.cpp, verified on HW 21), device
 * info and settings values from the original firmware's RAM.
 *
 * App -> BMS: AA 55 90 EB <cmd> <len> <value u32 LE> <9 bytes> <sum>, 20 bytes
 * BMS -> app: 55 AA EB 90 <type> <counter> ... <sum>, 300 bytes
 * sum = bytes before it added up, low 8 bits.
 */

namespace jk {

constexpr int FRAME_LEN = 300;
constexpr int COMMAND_LEN = 20;

enum : uint8_t {
	CMD_CELL_INFO = 0x96,		// settings frame, then cell info ~1 Hz
	CMD_DEVICE_INFO = 0x97,
	// Extensions (docs/protocol.md): the stock firmware answers
	// them with ACK_UNKNOWN, so an app tells the two apart
	CMD_EXT_INFO = 0xc0,		// frame 0x10
	CMD_EXT_SETTINGS = 0xc1,	// frame 0x11
	CMD_EXT_WRITE = 0xc2,		// value u32 at 6, setting id at 10
	CMD_EXT_CURRENT_CAL = 0xc3,	// frame 0x12
};

enum : uint8_t {
	FRAME_SETTINGS = 0x01,
	FRAME_CELL_INFO = 0x02,
	FRAME_DEVICE_INFO = 0x03,
	FRAME_SYSLOG = 0x05,
	FRAME_EXT_INFO = 0x10,		// extension
	// App -> BMS, the settings import (.jkcfg): its 01 and 03, retyped
	FRAME_IMPORT_SETTINGS = 0x04,
	FRAME_IMPORT_DEVICE_INFO = 0x07,
	FRAME_EXT_SETTINGS = 0x11,	// extension
	FRAME_EXT_CURRENT_CAL = 0x12,	// extension
};

struct Command
{
	uint8_t code;		// a command above, or a settings register to write
	uint8_t length;
	uint32_t value;
	uint8_t raw[COMMAND_LEN];	// the whole command, for logging
};

/* Picks 20-byte commands out of the UART byte stream */
class CommandParser
{
public:
	/* true when b completed a command with a valid checksum */
	bool feed(uint8_t b, Command &out);

	/* In the middle of a command: the bytes aren't console text */
	bool busy() const { return m_len > 0; }

	/* Bytes of an unfinished command held; drop() forgets them (a
	 * command that stopped short: the link stayed quiet) */
	int pending() const { return m_len; }
	void drop() { m_len = 0; }

	/* After feed() returned false: a whole 20 bytes came with a wrong
	 * checksum; raw holds them. Clears the flag */
	bool take_bad(uint8_t raw[COMMAND_LEN]);

private:
	uint8_t m_buf[COMMAND_LEN] = {};
	int m_len = 0;
	bool m_bad = false;
};

/* Picks 300-byte frames (55 AA EB 90, the app's settings import) out of
 * the byte stream, into buf (FRAME_LEN bytes; the sender's frame buffer:
 * no RAM to spare on 20 KB, so nothing may be built in it while busy()).
 * The header's first byte is 'U': held while the header matches, given
 * back (take_back) when it stops matching, so console text loses nothing */
class FrameParser
{
public:
	explicit FrameParser(uint8_t *buf) : m_buf(buf) {}

	enum Result { NOT_OURS, HELD, DONE };
	/* DONE: frame() holds a whole frame with a valid checksum */
	Result feed(uint8_t b);
	const uint8_t *frame() const { return m_buf; }

	/* Bytes held for a header that then didn't match, to pass on before
	 * the byte just fed (when that one is NOT_OURS); out has room for 4 */
	int take_back(uint8_t *out);

	bool busy() const { return m_len > 0; }
	int pending() const { return m_len; }
	void drop() { m_len = 0; }

	/* After feed(): a whole frame came with a wrong checksum. Clears it */
	bool take_bad();

private:
	uint8_t *m_buf;
	int m_len = 0;
	int m_nback = 0;	// header bytes to give back
	bool m_bad = false;
};

struct CellData
{
	uint8_t count = 0;
	uint16_t mv[32] = {};
	uint16_t resistance_mohm[32] = {};
	bool wire_valid = false;		// a wire scan finished: show fields 7, 9
	uint32_t wire_abnormal = 0;		// bit n: cell n wire abnormal
	int16_t mos_temp_dc = 0;	// 0.1 °C
	int16_t temp1_dc = 0;
	int16_t temp2_dc = 0;
	int32_t current_ma = 0;		// positive = charging
	/* System alarms (frame 02 at 166, the app's sysAlarm): bit 0 abnormal
	 * balance wire, bit 2 cell count not equal to the settings */
	uint32_t alarms = 0;
	uint32_t sleep_s = 0;		// 270: time to smart sleep, s
	uint8_t cell_type = 0;		// 275: 0 LFP, 1 Li-ion, 2 LTO (from the OVP)
	uint8_t soc = 0;
	uint32_t remaining_mah = 0;
	uint32_t nominal_mah = 0;
	uint32_t cycles = 0;
	uint32_t cycle_mah = 0;
	uint32_t run_s = 0;		// the run clock (syslog.h)
	uint32_t rtc_s = 0;		// 262: the clock, s since 2020-01-01; 0 unset
	bool charge_on = false;
	bool discharge_on = false;
	bool precharge_on = false;	// the app's Pre-Discharge
	bool balance_on = false;
	uint8_t sensors = 0;		// present: bit 0 MOS, 1.. T1..
	uint8_t balance_action = 0;	// 0 idle, 1 charging a cell, 2 discharging one
	uint8_t balance_draw = 0;	// 282 (extension): cell drawn from, from 1; 0 none
	uint8_t balance_push = 0;	// 283 (extension): cell pushed into, from 1; 0 none
	int16_t balance_ma = 0;
};

/* Settings words 0..33 as in the EEPROM (index n at frame offset 6 + 4n)
 * and the device address (setting 66) */
struct Settings
{
	uint32_t word[34] = {};
	uint16_t address = 1;
	uint32_t precharge_s = 0;	// frame 274
};

/* Sent after every command, as the original (BD6A V19.04 FUN_08006b8c):
 * AA 55 90 EB C8 01 <result> 0... <sum>, 20 bytes. The app waits for it */
enum : uint8_t {
	ACK_FAILED = 0,
	ACK_OK = 1,
	ACK_UNKNOWN = 2,
};
void build_ack(uint8_t *frame, uint8_t result);

/* Each fills a whole frame, counter goes to byte 5 */
/* block: the device info block from the EEPROM (JK_DEVINFO_*, the original
 * sends its RAM copy); null: built-in values copied from the original.
 * run_s / power_ons: the total run time and power-on count (syslog.h),
 * over the block's */
void build_device_info(uint8_t *frame, uint8_t counter, uint32_t run_s, uint32_t power_ons,
	const uint8_t *block = nullptr);
/* The system log, frame 05: its 255 bytes (syslog.h) */
void build_syslog(uint8_t *frame, uint8_t counter, const uint8_t *log);
/* block: the whole EEPROM block, bytes 1..0x124: the original sends exactly
 * this (its RAM copy, BD6A V19.04 FUN_0800696c); nullptr: from s. May
 * already be in place, at frame + 6 */
void build_settings(uint8_t *frame, uint8_t counter, const Settings &s, const uint8_t *block);
void build_cell_info(uint8_t *frame, uint8_t counter, const CellData &cells);

/*
 * Extensions. Detect: the device info frame (03) carries a marker
 * in a spare field the app doesn't read: 206 "JKCUSTOM", 214 EXT_VERSION,
 * 215 u16 EXT_CAPS. Send the commands below only after seeing it: the
 * stock firmware beeps at each command, unknown ones too.
 * Frame 0x10, extension info:
 *   6  8  magic "JKCUSTOM"
 *   14 1  extension protocol version (EXT_VERSION)
 *   16 4  capabilities, u32 (EXT_CAP_*)
 *   20 24 firmware build, text, NUL padded
 *   44 1  board cells (most)
 * Frame 0x11, extension settings (fields only ever appended):
 *   6  1  charge limit kind: 0 off, 1 SOC, 2 highest cell
 *   7  1  SOC upper %       8  1  SOC lower %
 *   9  2  upper mV, u16     11 2  lower mV, u16
 *   13 2  mV allowed from   15 2  mV allowed to
 *   17 1  state: bit 0 upper reached, 1 lower reached, 2 armed (charging
 *         switched on under the upper: off there)
 *   18 1  balance when: bit 0 charging, 1 idle, 2 discharging (7: always)
 *   19 2  idle current, mA, u16   21 2  settle time, s, u16
 *   23 1  pack state: 0 no current reading, 1 charging, 2 idle,
 *         3 discharging, 4 settling
 *   24 1  balancing forced (balance.h): 1 now
 *   25 1  ... what holds it back, FORCE_WAIT_*
 *   26 1  how the last one ended, FORCE_END_*
 * Frame 0x12, current calibration (ExtCurrentCal):
 *   6  1  share: 0 own tables, 1 charge's for both, 2 discharge's
 *   7  1  most points a table (16)
 *   8  1  charge points from: 0 none (a factor), 1 factory, 2 user,
 *         3 the other direction    9 1 the same, discharge
 *   10 1  charge points             11 1 discharge points
 *   12 1  flags: bit 0 current valid, 1 user charge table, 2 user
 *         discharge table, 3 factory charge table, 4 factory discharge
 *         table (in use or not), 5 JK's factory correction, 6 always 1:
 *         bits 3..5 are told, 7 the built-in scale is a measured one
 *                                   13 1 aux frame number, low byte
 *   14 2  charge counts now         16 2 discharge counts now
 *   18 4  current, mA, i32          22 4 before the temperature drift, i32
 *   26 4  discharge mA per charge mA at the same counts, 10000 = 1.0
 *   32 16 x 6  charge points: u16 counts x 10, u32 mA
 *   128 16 x 6 discharge points
 * Write (CMD_EXT_WRITE), value at 6 (u32), id at 10 (EXT_SET_*), 11 u16
 * second value (EXT_SET_CAL_POINT)
 * Frame 02 (cell info), in the app's spare field 73 (282..286, no member
 * name: the app doesn't read it, its enable bit stays off):
 *   282 1  cell the balancer draws from (highest), from 1; 0 none
 *   283 1  cell it pushes into (lowest), from 1; 0 none
 *   284 3  reserved, 0
 */
constexpr char EXT_MAGIC[8] = { 'J', 'K', 'C', 'U', 'S', 'T', 'O', 'M' };
constexpr uint8_t EXT_VERSION = 1;
enum : uint32_t {
	EXT_CAP_CHARGE_LIMIT = 1u << 0,		// SOC and highest-cell kinds
	EXT_CAP_BALANCE_CELLS = 1u << 1,	// frame 02: 282 draw cell, 283 push cell
	EXT_CAP_BALANCE_MODE = 1u << 2,		// frame 0x11 18..23, ids 3..5
	EXT_CAP_CURRENT_CAL = 1u << 3,		// frame 0x12, ids 6..12
	EXT_CAP_BALANCE_FORCE = 1u << 4,	// frame 0x11 24..26, id 13
};
/* What this build has */
constexpr uint32_t EXT_CAPS = EXT_CAP_CHARGE_LIMIT | EXT_CAP_BALANCE_CELLS | EXT_CAP_BALANCE_MODE
	| EXT_CAP_CURRENT_CAL | EXT_CAP_BALANCE_FORCE;
enum : uint8_t {
	EXT_SET_LIMIT_OFF = 0,		// value ignored
	EXT_SET_LIMIT_SOC = 1,		// value: upper % | lower % << 8
	EXT_SET_LIMIT_MV = 2,		// value: upper mV | lower mV << 16
	EXT_SET_BAL_WHEN = 3,		// value: balance when bits, 1..7
	EXT_SET_BAL_IDLE_MA = 4,	// value: idle current, mA
	EXT_SET_BAL_SETTLE_S = 5,	// value: settle time, s
	// Current tables (calib.h). Direction: 0 charge, 1 discharge
	EXT_SET_CAL_EDIT = 6,		// value: direction | 0x100 from empty
	EXT_SET_CAL_POINT = 7,		// value: mA, second: counts x 10
	EXT_SET_CAL_DELETE = 8,		// value: counts x 10
	EXT_SET_CAL_SAVE = 9,		// value: direction being edited
	EXT_SET_CAL_OFF = 10,		// value: direction, its user table
	EXT_SET_CAL_SHARE = 11,		// value: as frame 0x12's 6
	EXT_SET_CAL_COPY = 12,		// value: direction to write
	EXT_SET_BAL_FORCE = 13,		// value: 1 start, 0 stop; not saved
};

struct ExtInfo
{
	uint32_t caps = 0;
	const char *build = "";
	uint8_t cells = 0;
};

struct ExtSettings
{
	uint8_t limit_kind = 0;
	uint8_t upper_pct = 0, lower_pct = 0;
	uint16_t upper_mv = 0, lower_mv = 0;
	uint16_t mv_min = 0, mv_max = 0;
	bool upper_reached = false, lower_reached = false, armed = false;
	uint8_t bal_when = 0;
	uint16_t bal_idle_ma = 0, bal_settle_s = 0;
	uint8_t pack = 0;
	bool force = false;
	uint8_t force_wait = 0, force_ended = 0;
};

constexpr int EXT_CAL_POINTS = 16;

struct ExtCurrentCal
{
	struct Dir
	{
		uint8_t src = 0, n = 0;
		bool user = false, factory = false;
		uint16_t counts = 0;
		uint16_t c10[EXT_CAL_POINTS] = {};
		uint32_t ma[EXT_CAL_POINTS] = {};
	} dir[2];		// charge, discharge
	uint8_t share = 0;
	bool valid = false;
	bool jk_factory = false, builtin = false;
	uint8_t seq = 0;
	int32_t ma = 0, raw_ma = 0;
	uint32_t ratio = 10000;
};

void build_ext_info(uint8_t *frame, uint8_t counter, const ExtInfo &info);
void build_ext_settings(uint8_t *frame, uint8_t counter, const ExtSettings &s);

/* An extension write's setting id and value */
inline uint8_t ext_write_id(const Command &c) { return c.raw[10]; }
inline uint16_t ext_write_second(const Command &c) { return (uint16_t)(c.raw[11] | c.raw[12] << 8); }
void build_ext_current_cal(uint8_t *frame, uint8_t counter, const ExtCurrentCal &c);

}

#endif
