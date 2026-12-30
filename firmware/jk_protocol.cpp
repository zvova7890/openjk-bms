#include <string.h>

#include "jk_protocol.h"
#include "settings.h"

namespace jk {

static const uint8_t COMMAND_HEADER[4] = { 0xAA, 0x55, 0x90, 0xEB };
static const uint8_t FRAME_HEADER[4] = { 0x55, 0xAA, 0xEB, 0x90 };


static uint8_t checksum(const uint8_t *d, int len)
{
	uint8_t sum = 0;
	for( int i = 0; i < len; ++i )
		sum += d[i];
	return sum;
}


static void put_u8(uint8_t *f, int o, uint8_t v) { f[o] = v; }

static void put_u16(uint8_t *f, int o, uint16_t v)
{
	f[o] = v;
	f[o + 1] = v >> 8;
}

static void put_u32(uint8_t *f, int o, uint32_t v)
{
	f[o] = v;
	f[o + 1] = v >> 8;
	f[o + 2] = v >> 16;
	f[o + 3] = v >> 24;
}

/* Zero padded, may fill the field completely without a terminator */
static void put_str(uint8_t *f, int o, int field_len, const char *s)
{
	size_t n = strlen(s);
	memcpy(f + o, s, n < (size_t)field_len ? n : field_len);
}


/* The EEPROM's settings and device info blocks */
#define BLOCK_LEN 0x124

static void begin(uint8_t *f, uint8_t type, uint8_t counter)
{
	memset(f, 0, FRAME_LEN);
	memcpy(f, FRAME_HEADER, 4);
	f[4] = type;
	f[5] = counter;
}

/* As begin(), with a whole EEPROM block after the head; block may already
 * be in place, at f + 6 */
static void begin_block(uint8_t *f, uint8_t type, uint8_t counter, const uint8_t *block)
{
	memmove(f + 6, block, BLOCK_LEN);
	memset(f + 6 + BLOCK_LEN, 0, FRAME_LEN - 6 - BLOCK_LEN);
	memcpy(f, FRAME_HEADER, 4);
	f[4] = type;
	f[5] = counter;
}

static void finish(uint8_t *f)
{
	f[FRAME_LEN - 1] = checksum(f, FRAME_LEN - 1);
}


bool CommandParser::feed(uint8_t b, Command &out)
{
	// Resync on the header: drop bytes until it matches
	if( m_len < 4 && b != COMMAND_HEADER[m_len] ) {
		m_len = b == COMMAND_HEADER[0] ? 1 : 0;
		if( m_len )
			m_buf[0] = b;
		return false;
	}

	m_buf[m_len++] = b;
	if( m_len < COMMAND_LEN )
		return false;

	m_len = 0;
	if( checksum(m_buf, COMMAND_LEN - 1) != m_buf[COMMAND_LEN - 1] ) {
		m_bad = true;
		return false;
	}
	memcpy(out.raw, m_buf, COMMAND_LEN);

	out.code = m_buf[4];
	out.length = m_buf[5];
	out.value = m_buf[6] | m_buf[7] << 8 | m_buf[8] << 16 | (uint32_t)m_buf[9] << 24;
	return true;
}


FrameParser::Result FrameParser::feed(uint8_t b)
{
	if( m_len < 4 ) {
		// The header: only counted (the buffer may be the sender's until
		// it's whole)
		if( b != FRAME_HEADER[m_len] ) {
			// Stopped matching: what was held isn't a frame
			m_nback = m_len;
			m_len = 0;
			if( b != FRAME_HEADER[0] )
				return NOT_OURS;
		}
		if( ++m_len == 4 )
			memcpy(m_buf, FRAME_HEADER, 4);
		return HELD;
	}
	m_buf[m_len++] = b;
	if( m_len < FRAME_LEN )
		return HELD;
	m_len = 0;
	if( checksum(m_buf, FRAME_LEN - 1) != m_buf[FRAME_LEN - 1] ) {
		m_bad = true;
		return HELD;
	}
	return DONE;
}


int FrameParser::take_back(uint8_t *out)
{
	int n = m_nback;
	memcpy(out, FRAME_HEADER, n);
	m_nback = 0;
	return n;
}


bool FrameParser::take_bad()
{
	bool b = m_bad;
	m_bad = false;
	return b;
}


void build_ack(uint8_t *f, uint8_t result)
{
	memset(f, 0, COMMAND_LEN);
	memcpy(f, COMMAND_HEADER, 4);
	f[4] = 0xc8;
	f[5] = 1;
	f[6] = result;
	f[COMMAND_LEN - 1] = checksum(f, COMMAND_LEN - 1);
}


bool CommandParser::take_bad(uint8_t raw[COMMAND_LEN])
{
	if( !m_bad )
		return false;
	m_bad = false;
	memcpy(raw, m_buf, COMMAND_LEN);
	return true;
}


/* Frame bytes 150..297 of the original's device info (copied from its RAM
 * block, 0x124 bytes from byte 6, BD6A V19.04 FUN_08006a48): feature and
 * protocol bitmaps the app checks, meaning mostly unknown */
#ifdef BMS_DEVICE_INFO_TAIL
static const uint8_t DEVICE_INFO_TAIL[] = BMS_DEVICE_INFO_TAIL;	// the model's (model.h)
#else
static const uint8_t DEVICE_INFO_TAIL[] = {
	0xff, 0xff, 0xff, 0xff, 0x1f, 0xe9, 0x1d, 0x02, 0x00, 0x00, 0x00, 0x00,
	0x90, 0x1f, 0x00, 0x00, 0x00, 0x00, 0xc0, 0xd8, 0xe7, 0xf7, 0x3c, 0x00,
	0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0xff, 0x67, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0xff, 0x0f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xff, 0x67, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x09, 0x08, 0x00, 0x01, 0x64, 0x00, 0x00, 0x00, 0x5f, 0x00, 0x00, 0x00,
	0x3c, 0x00, 0x00, 0x00, 0x32, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x10, 0x0e, 0x00, 0x00, 0x32, 0x32, 0x01, 0x1e,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0xfe, 0x9f, 0x69, 0x9f, 0x0f, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00,
};
#endif
static_assert(sizeof DEVICE_INFO_TAIL == 298 - 150, "device info tail");

/* Device info byte 298, the app's "Protocol Version": 0 as the 15.41 */
#ifndef BMS_PROTOCOL_VERSION
#define BMS_PROTOCOL_VERSION 0
#endif
#define PROTOCOL_VERSION_AT 298


/* What the app offers (models/<model>/model.h): the device info's
 * command support flags, the settings frame's enable flags */
#define CMD_SUPPORT      150
#define SETTINGS_ENABLE  287
/* The extension marker in the app's first spare field (its table's
 * "备用1", no member: the app doesn't read it; zeros in the original) */
#define EXT_MARKER       206


static void put_ext_marker(uint8_t *f)
{
	memcpy(f + EXT_MARKER, EXT_MAGIC, sizeof EXT_MAGIC);
	f[EXT_MARKER + 8] = EXT_VERSION;
	put_u16(f, EXT_MARKER + 9, (uint16_t)EXT_CAPS);
}




void build_device_info(uint8_t *f, uint8_t counter, uint32_t run_s, uint32_t power_ons,
	const uint8_t *block)
{
	if( block ) {
		begin_block(f, FRAME_DEVICE_INFO, counter, block);
		// The version the firmware claims, not the record's: the original
		// reports its own (header), and a record a V19 image left in the
		// EEPROM ("19.21" on a 21F board) leaves the app waiting
		put_str(f, 30, 8, BMS_SOFTWARE);
		put_u32(f, 38, run_s);
		put_u32(f, 42, power_ons);
		// From 150 on the original fills the block at run time (command
		// support flags, protocol bitmaps and versions, enable flags; zeros
		// or stale in the EEPROM). Without them the app hides features
		// (settings password, cell type, ...): the original's RAM values
		memcpy(f + 150, DEVICE_INFO_TAIL, sizeof DEVICE_INFO_TAIL);
		f[PROTOCOL_VERSION_AT] = BMS_PROTOCOL_VERSION;
		memcpy(f + CMD_SUPPORT, setting::APP_COMMANDS, sizeof setting::APP_COMMANDS);
		put_ext_marker(f);
		finish(f);
		return;
	}

	begin(f, FRAME_DEVICE_INFO, counter);
	// The model's device info (models/<model>/model.h)
	put_str(f, 6, 16, BMS_MODEL);
	put_str(f, 22, 8, BMS_HARDWARE);	// "15S": the app's 32S layout
	put_str(f, 30, 8, BMS_SOFTWARE);
	put_u32(f, 38, run_s);
	put_u32(f, 42, power_ons);
	put_str(f, 46, 16, BMS_NAME);
	put_str(f, 62, 16, BMS_PASSCODE);
	put_str(f, 78, 8, BMS_DATE);
	put_str(f, 86, 16, BMS_SERIAL);		// serial number (16 bytes, the
	put_str(f, 98, 4, "000");		// original has "000" at its end)
	put_str(f, 102, 16, BMS_USER_DATA);
	put_str(f, 118, 16, BMS_SETUP_PASSCODE);
	put_str(f, 134, 16, BMS_USER_DATA2);
	memcpy(f + 150, DEVICE_INFO_TAIL, sizeof DEVICE_INFO_TAIL);
	f[PROTOCOL_VERSION_AT] = BMS_PROTOCOL_VERSION;
	memcpy(f + CMD_SUPPORT, setting::APP_COMMANDS, sizeof setting::APP_COMMANDS);
	put_ext_marker(f);

	finish(f);
}


void build_syslog(uint8_t *f, uint8_t counter, const uint8_t *log)
{
	begin(f, FRAME_SYSLOG, counter);
	memcpy(f + 6, log, 255);
	finish(f);
}


void build_settings(uint8_t *f, uint8_t counter, const Settings &s, const uint8_t *block)
{
	if( block ) {
		begin_block(f, FRAME_SETTINGS, counter, block);
		memcpy(f + SETTINGS_ENABLE, setting::APP_SHOW, sizeof setting::APP_SHOW);
		finish(f);
		return;
	}

	begin(f, FRAME_SETTINGS, counter);
	// Same order as the EEPROM settings (README): smart sleep voltage, cell
	// UVP, ..., balance start voltage. Voltages mV, currents mA,
	// temperatures 0.1 °C. Register for a write = (offset - 2) / 4
	for( int n = 0; n < 34; ++n )
		put_u32(f, 6 + n * 4, s.word[n]);

	put_u16(f, 270, s.address);	// device address
	put_u32(f, 274, s.precharge_s);	// discharge precharge time, s
	// 278..286 as in the original: 278 the app's current range
	put_u32(f, 278, 300000);
	put_u8(f, 282, 0x90);	// switch word: display always on (bit 4), parallel limiter off (bit 7)
	put_u8(f, 283, 0x30);
	put_u8(f, 285, 0x0a);
	put_u8(f, 286, 24);	// smart sleep after, h
	memcpy(f + SETTINGS_ENABLE, setting::APP_SHOW, sizeof setting::APP_SHOW);

	finish(f);
}


void build_cell_info(uint8_t *f, uint8_t counter, const CellData &c)
{
	begin(f, FRAME_CELL_INFO, counter);

	uint32_t enabled = 0, total_mv = 0;
	uint16_t min_mv = 0xffff, max_mv = 0;
	uint8_t min_i = 0, max_i = 0;

	uint32_t valid = 0;
	for( int i = 0; i < c.count && i < 32; ++i ) {
		put_u16(f, 80 + i * 2, c.resistance_mohm[i]);
		// As the original: a cell outside 600..4800 mV reads 0 and isn't
		// present (70), nor counted below
		if( c.mv[i] < 600 || c.mv[i] > 4800 )
			continue;
		put_u16(f, 6 + i * 2, c.mv[i]);
		enabled |= 1u << i;
		++valid;
		total_mv += c.mv[i];
		if( c.mv[i] < min_mv ) {
			min_mv = c.mv[i];
			min_i = i;
		}
		if( c.mv[i] > max_mv ) {
			max_mv = c.mv[i];
			max_i = i;
		}
	}

	put_u32(f, 70, enabled);
	put_u32(f, 146, c.wire_abnormal);
	if( valid ) {
		put_u16(f, 74, total_mv / valid);	// average
		put_u16(f, 76, max_mv - min_mv);	// delta
		put_u8(f, 78, max_i);
		put_u8(f, 79, min_i);
	}

	put_u16(f, 144, c.mos_temp_dc);
	put_u32(f, 150, total_mv);
	put_u32(f, 158, c.current_ma);
	put_u16(f, 162, c.temp1_dc);
	put_u16(f, 164, c.temp2_dc);
	put_u32(f, 166, c.alarms);
	put_u16(f, 170, (uint16_t)c.balance_ma);	// balance current
	put_u8(f, 172, c.balance_action);
	// Extension, in the app's spare field 73 (no member name, not shown): the
	// balancer's cells, from 1, 0 while idle (the stock firmware's zeros)
	put_u8(f, 282, c.balance_draw);
	put_u8(f, 283, c.balance_push);
	put_u8(f, 173, c.soc);
	put_u32(f, 174, c.remaining_mah);
	put_u32(f, 178, c.nominal_mah);
	put_u32(f, 182, c.cycles);
	put_u32(f, 186, c.cycle_mah);	// cycle capacity
	put_u8(f, 190, 100);		// SOH
	put_u8(f, 191, c.precharge_on);	// pre-discharge: precharging
	put_u32(f, 194, c.run_s);
	put_u8(f, 198, c.charge_on);
	put_u8(f, 199, c.discharge_on);
	// 200 is an alarm word in the app's table, not "balancing": the app
	// shows the balancer from 172

	// Battery power, mW
	uint32_t ma = c.current_ma < 0 ? -c.current_ma : c.current_ma;
	put_u32(f, 154, (uint32_t)((uint64_t)total_mv * ma / 1000));

	// Sensors present: bit 0 MOS, 1.. battery T1..
	put_u8(f, 214, c.sensors);
	put_u32(f, 262, c.rtc_s);	// the app's "RTC Counter"
	put_u32(f, 270, c.sleep_s);
	put_u8(f, 275, c.cell_type);

	// The app shows a field only when its bit is set here: bit n = field n
	// of the app's frame 02 table (JK-BXAXS-XP, from 1). Only what is filled
	static const uint8_t SHOWN[] = {
		1,		// cell voltages
		3, 4, 5, 6,	// average, delta, highest and lowest cell
		8,		// MOS temperature
		10, 11, 12,	// battery voltage, power, current
		13, 14,		// battery temperatures 1, 2
		15,		// system alarms
		16, 17,		// balance current, balance status
		18, 19, 20,	// SOC, remaining and full capacity
		21, 22, 23,	// cycles, cycle capacity, SOH
		24,		// pre-discharge (precharge running)
		26,		// runtime
		27, 28,		// charge, discharge MOSFET
		36,		// sensors present
		63,		// RTC counter (the clock)
		65,		// time to smart sleep
		67,		// cell type
	};
	if( c.wire_valid ) {
		f[287] |= 1 << 7;	// wire resistance
		f[288] |= 1 << 1;	// 9: wire resistance status
	}
	for( uint8_t n : SHOWN )
		f[287 + n / 8] |= (uint8_t)(1 << (n % 8));

	finish(f);
}



void build_ext_info(uint8_t *f, uint8_t counter, const ExtInfo &info)
{
	begin(f, FRAME_EXT_INFO, counter);
	memcpy(f + 6, EXT_MAGIC, sizeof EXT_MAGIC);
	f[14] = EXT_VERSION;
	put_u32(f, 16, info.caps);
	strncpy((char *)f + 20, info.build, 23);
	f[44] = info.cells;
	finish(f);
}


void build_ext_settings(uint8_t *f, uint8_t counter, const ExtSettings &s)
{
	begin(f, FRAME_EXT_SETTINGS, counter);
	f[6] = s.limit_kind;
	f[7] = s.upper_pct;
	f[8] = s.lower_pct;
	put_u16(f, 9, s.upper_mv);
	put_u16(f, 11, s.lower_mv);
	put_u16(f, 13, s.mv_min);
	put_u16(f, 15, s.mv_max);
	f[17] = (uint8_t)((s.upper_reached ? 1 : 0) | (s.lower_reached ? 2 : 0) | (s.armed ? 4 : 0));
	f[18] = s.bal_when;
	put_u16(f, 19, s.bal_idle_ma);
	put_u16(f, 21, s.bal_settle_s);
	f[23] = s.pack;
	f[24] = s.force;
	f[25] = s.force_wait;
	f[26] = s.force_ended;
	finish(f);
}


void build_ext_current_cal(uint8_t *f, uint8_t counter, const ExtCurrentCal &c)
{
	begin(f, FRAME_EXT_CURRENT_CAL, counter);
	f[6] = c.share;
	f[7] = EXT_CAL_POINTS;
	f[12] = (uint8_t)((c.valid ? 1 : 0) | (c.jk_factory ? 0x20 : 0) | 0x40 | (c.builtin ? 0x80 : 0));
	f[13] = c.seq;
	for (int d = 0; d < 2; ++d) {
		const ExtCurrentCal::Dir &t = c.dir[d];
		f[8 + d] = t.src;
		f[10 + d] = t.n;
		if (t.user)
			f[12] |= (uint8_t)(2 << d);
		if (t.factory)
			f[12] |= (uint8_t)(8 << d);
		put_u16(f, 14 + d * 2, t.counts);
		for (int k = 0; k < t.n && k < EXT_CAL_POINTS; ++k) {
			put_u16(f, 32 + d * 96 + k * 6, t.c10[k]);
			put_u32(f, 34 + d * 96 + k * 6, t.ma[k]);
		}
	}
	put_u32(f, 18, (uint32_t)c.ma);
	put_u32(f, 22, (uint32_t)c.raw_ma);
	put_u32(f, 26, c.ratio);
	finish(f);
}

}
