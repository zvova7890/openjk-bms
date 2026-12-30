#include <FreeRTOS.h>
#include <task.h>

#include <string.h>

#include "calib.h"
#include "cells.h"
#include "eeprom.h"
#include "jk_write.h"
#include "log.h"
#include "protect.h"
#include "settings.h"
#include "syslog.h"

#define SWITCH_WORD 0x115	// u16, setting 69's low half
#define SLEEP_HOURS 0x119

/* Text commands: device info block offset and field length */
struct Text
{
	uint8_t code;
	uint16_t offset;	// in the block = frame offset - 6
	uint8_t len;
	const char *name;
};

static const Text TEXT[] = {
	{ 0x9b, 40, 16, "device name" },
	{ 0x9c, 56, 16, "Bluetooth password" },
	{ 0x9e, 72, 8, "first-on date" },
	{ 0x9f, 96, 16, "user data" },
	{ 0xa0, 112, 16, "settings password" },
	{ 0xa2, 128, 16, "user data 2" },
};

/* Switch word bits by command (0x27..0x34) */
static const struct { uint8_t code; uint16_t bit; } SWITCH_BIT[] = {
	{ 0x27, 0x0001 }, { 0x28, 0x0002 }, { 0x2b, 0x0010 }, { 0x2d, 0x0040 },
	{ 0x2e, 0x0080 }, { 0x2f, 0x0100 }, { 0x30, 0x0200 }, { 0x32, 0x0800 },
	{ 0x33, 0x1000 }, { 0x34, 0x2000 },
};


static bool read_word(uint16_t addr, uint32_t &v)
{
	uint8_t b[4];
	if( !eeprom_read(addr, b, 4) )
		return false;
	v = b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
	return true;
}


static bool write_word(uint16_t addr, uint32_t v)
{
	uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
	uint32_t back;
	return eeprom_write(addr, b, 4) && read_word(addr, back) && back == v;
}


/* A setting from the app: its word, range and the original's order checks
 * (models/<model>/model.h) */
static uint8_t write_setting(const setting::AppRange &r, uint32_t value)
{
	int n = r.n;
	int32_t v = (int32_t)value;
	if (v < r.min || v > r.max) {
		log_printf("JK: setting %d = %ld out of range %ld..%ld", n, (long)v, (long)r.min, (long)r.max);
		return jk::ACK_FAILED;
	}
	uint32_t other;
	if (r.under >= 0 && (!read_word(1 + r.under * 4, other) || v >= (int32_t)other)) {
		log_printf("JK: setting %d = %ld not under setting %d", n, (long)v, r.under);
		return jk::ACK_FAILED;
	}
	if (r.over >= 0 && (!read_word(1 + r.over * 4, other) || v <= (int32_t)other)) {
		log_printf("JK: setting %d = %ld not over setting %d", n, (long)v, r.over);
		return jk::ACK_FAILED;
	}
	if( !write_word(1 + n * 4, value) ) {
		log_printf("JK: setting %d: EEPROM write failed", n);
		return jk::ACK_FAILED;
	}
	log_printf("JK: setting %d = %ld", n, (long)v);
	return jk::ACK_OK;
}


/* A battery type preset: its settings written together, not checked
 * against what was there (they hold among themselves: settings.h) */
static uint8_t write_preset(const setting::Preset &p)
{
	int n = 0;
	for (const setting::PresetValue &x : p.v) {
		if (x.id < 0)
			continue;
		if (!write_word(1 + x.id * 4, (uint32_t)x.v)) {
			log_printf("JK: preset %s: setting %d: EEPROM write failed after %d", p.name, x.id, n);
			return jk::ACK_FAILED;
		}
		++n;
	}
	log_printf("JK: preset %s: %d cell voltage settings", p.name, n);
	// As the original: events 0x43..0x45 for commands 0x68..0x6a
	syslog_event((uint8_t)(ev::PRESET + p.code - 0x68));
	return jk::ACK_OK;
}


static uint8_t write_text(const Text &t, const jk::Command &cmd)
{
	uint8_t field[16] = {};
	int n = cmd.length;
	if( n > jk::COMMAND_LEN - 7 )
		n = jk::COMMAND_LEN - 7;
	if( n > t.len )
		n = t.len;
	memcpy(field, cmd.raw + 6, n);

	uint16_t addr = JK_DEVINFO_ADDR + t.offset;
	if( t.code == 0x9e ) {
		// As the original: the first-on date is set once
		uint8_t now[6];
		if( !eeprom_read(addr, now, sizeof now) || memcmp(now, "000000", 6) ) {
			log_printf("JK: %s already set", t.name);
			return jk::ACK_FAILED;
		}
	}
	uint8_t back[16];
	if( !eeprom_write(addr, field, t.len) || !eeprom_read(addr, back, t.len)
	    || memcmp(back, field, t.len) ) {
		log_printf("JK: %s: EEPROM write failed", t.name);
		return jk::ACK_FAILED;
	}
	log_printf("JK: %s = \"%.*s\"", t.name, n, (const char *)field);
	return jk::ACK_OK;
}


static uint8_t write_switches(uint16_t mask, uint16_t value)
{
	uint8_t b[2];
	if( !eeprom_read(SWITCH_WORD, b, 2) )
		return jk::ACK_FAILED;
	uint16_t w = (uint16_t)(b[0] | b[1] << 8);
	w = (uint16_t)((w & ~mask) | (value & mask));
	b[0] = (uint8_t)w;
	b[1] = (uint8_t)(w >> 8);
	if( !eeprom_write(SWITCH_WORD, b, 2) )
		return jk::ACK_FAILED;
	log_printf("JK: switch word = 0x%04x", w);
	return jk::ACK_OK;
}


/* EEPROM bytes changed only: an import rewrites the whole block, mostly
 * the same values (each byte written takes up to 5 ms) */
static bool write_changed(uint16_t addr, const uint8_t *buf, int n)
{
	uint8_t now[16];
	for( int i = 0; i < n; i += sizeof now ) {
		int k = n - i < (int)sizeof now ? n - i : (int)sizeof now;
		if( !eeprom_read(addr + i, now, k) )
			return false;
		for( int j = 0; j < k; ++j )
			if( now[j] != buf[i + j] && !eeprom_write(addr + i + j, buf + i + j, 1) )
				return false;
		uint8_t back[16];
		if( !eeprom_read(addr + i, back, k) || memcmp(back, buf + i, k) )
			return false;
	}
	return true;
}


static uint32_t word_at(const uint8_t *b, int n)
{
	b += n * 4;
	return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
}


static TickType_t import_at;	// when a 07 was taken
static bool import_open;


static uint8_t import_device_info(const uint8_t *f)
{
	// This board's model: its device info block's, else the built-in one
	char model[17] = {};
	uint8_t marker = 0;
	if( !eeprom_read(JK_DEVINFO_MARKER, &marker, 1) || marker != 0x5a
	    || !eeprom_read(JK_DEVINFO_ADDR, (uint8_t *)model, 16) || !model[0] ) {
		memset(model, 0, sizeof model);
		strncpy(model, BMS_MODEL, 16);
	}
	if( strncmp((const char *)f + 6, model, 16) ) {
		log_printf("JK: import: model \"%.16s\", this board is \"%s\"", (const char *)f + 6, model);
		return jk::ACK_FAILED;
	}
	log_printf("JK: import: device info of \"%.16s\" (sw \"%.8s\", serial \"%.16s\")",
		(const char *)f + 6, (const char *)f + 30, (const char *)f + 86);
	// Only into a block that's there (it holds the name, serial, ...)
	if( marker == 0x5a ) {
		for( const Text &t : TEXT ) {
			if( t.code == 0x9b || t.code == 0x9e )
				continue;	// as the original: the name and first-on date stay
			if( !write_changed(JK_DEVINFO_ADDR + t.offset, f + 6 + t.offset, t.len) ) {
				log_printf("JK: import: %s: EEPROM write failed", t.name);
				return jk::ACK_FAILED;
			}
		}
	}
	import_at = xTaskGetTickCount();
	import_open = true;
	return jk::ACK_OK;
}


static uint8_t import_settings(const uint8_t *f)
{
	if( !import_open || xTaskGetTickCount() - import_at > pdMS_TO_TICKS(JK_IMPORT_WINDOW_MS) ) {
		log_printf("JK: import: settings without the device info just before");
		return jk::ACK_FAILED;
	}
	import_open = false;
	const uint8_t *b = f + 6;	// the block, EEPROM 1..0x124
	for( const setting::AppRange &r : setting::APP_TABLE.r ) {
		int32_t v = (int32_t)word_at(b, r.n);
		if( v < r.min || v > r.max ) {
			log_printf("JK: import: setting %d = %ld out of range %ld..%ld", r.n, (long)v, (long)r.min,
				(long)r.max);
			return jk::ACK_FAILED;
		}
		if( (r.under >= 0 && v >= (int32_t)word_at(b, r.under))
		    || (r.over >= 0 && v <= (int32_t)word_at(b, r.over)) ) {
			log_printf("JK: import: setting %d = %ld out of order", r.n, (long)v);
			return jk::ACK_FAILED;
		}
	}
	for( int n = 0; n < 32; ++n ) {
		if( word_at(b, 34 + n) >= 2000000 ) {
			log_printf("JK: import: wire resistance %d out of range", n + 1);
			return jk::ACK_FAILED;
		}
	}
	if( !write_changed(1, b, setting::WORDS * 4) ) {
		log_printf("JK: import: settings: EEPROM write failed");
		return jk::ACK_FAILED;
	}
	uint8_t marker = 0x5a;
	if( !write_changed(0, &marker, 1) )
		return jk::ACK_FAILED;
	log_printf("JK: import: settings written (%d cells, capacity %lu mAh)", (int)word_at(b, 27),
		(unsigned long)word_at(b, 31));
	return jk::ACK_OK;
}


uint8_t jk_import(const uint8_t *f, uint8_t &changed)
{
	changed = 0;
	uint8_t r = jk::ACK_UNKNOWN;
	hw_lock();
	if( f[4] == jk::FRAME_IMPORT_DEVICE_INFO ) {
		r = import_device_info(f);
		changed = JK_CHANGED_DEVICE_INFO;
	} else if( f[4] == jk::FRAME_IMPORT_SETTINGS ) {
		r = import_settings(f);
		changed = JK_CHANGED_SETTINGS;
	}
	hw_unlock();
	if( r == jk::ACK_UNKNOWN )
		log_printf("JK: frame 0x%02x from the app not supported", f[4]);
	return r;
}


uint8_t jk_write(const jk::Command &cmd, uint8_t &changed)
{
	changed = 0;
	uint8_t code = cmd.code;
	uint32_t v = cmd.value;
	uint8_t r = jk::ACK_UNKNOWN;

	hw_lock();
	if (const setting::AppRange *a = setting::app_range(code)) {
		r = write_setting(*a, v);
		changed = JK_CHANGED_SETTINGS;
	} else if (const setting::Preset *p = setting::preset(code)) {
		r = write_preset(*p);
		changed = JK_CHANGED_SETTINGS;
	} else if( code == 0x23 ) {
		uint8_t cell = cmd.raw[10];
		if( cell < 32 && v < 2000000 && write_word(0x89 + cell * 4, v) ) {
			log_printf("JK: wire resistance %u = %lu", cell + 1, (unsigned long)v);
			r = jk::ACK_OK;
		} else {
			r = jk::ACK_FAILED;
		}
		changed = JK_CHANGED_SETTINGS;
	} else if( code == 0xbe ) {
		r = write_switches(0x3bd3, (uint16_t)v);
		changed = JK_CHANGED_SETTINGS;
	} else if( code == 0x39 ) {
		uint8_t h = (uint8_t)v;
		r = h >= 1 && h <= 100 && eeprom_write(SLEEP_HOURS, &h, 1) ? jk::ACK_OK : jk::ACK_FAILED;
		changed = JK_CHANGED_SETTINGS;
	} else if( code == 0x64 || code == 0x67 ) {
		// Calibration: the measured pack voltage (mV) / current (mA)
		const char *why = "";
		bool ok = code == 0x64 ? calib_pack_mv(v, why) : calib_current_ma(v, why);
		if( !ok )
			log_printf("JK: %s calibration %lu refused: %s", code == 0x64 ? "voltage" : "current",
				(unsigned long)v, why);
		r = ok ? jk::ACK_OK : jk::ACK_FAILED;
	} else if( code == 0x6c ) {
		// The app's clock, seconds since 2020-01-01 (syslog.h)
		clock_set(v);
		log_printf("JK: clock set, %lu s since 2020", (unsigned long)v);
		r = jk::ACK_OK;
	} else {
		for( auto &s : SWITCH_BIT ) {
			if( s.code == code ) {
				r = (v & 0xff) < 2 ? write_switches(s.bit, v ? s.bit : 0) : (uint8_t)jk::ACK_FAILED;
				changed = JK_CHANGED_SETTINGS;
			}
		}
		for( const Text &t : TEXT ) {
			if( t.code == code ) {
				r = write_text(t, cmd);
				changed = JK_CHANGED_DEVICE_INFO;
			}
		}
	}
	hw_unlock();

	if( r == jk::ACK_UNKNOWN )
		log_printf("JK: command 0x%02x = %lu not supported", code, (unsigned long)v);
	return r;
}
