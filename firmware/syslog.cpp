#include <stdlib.h>
#include <string.h>

#include <FreeRTOS.h>
#include <task.h>

#include "board.h"
#include "console.h"
#include "eeprom.h"
#include "jk_write.h"
#include "log.h"
#include "syslog.h"

// Where the board keeps it (syslog.h)
#define EE_LOG       BOARD_SYSLOG_ADDR
#define EE_RECORDS   (EE_LOG + 5)
#define EE_RUN       (JK_DEVINFO_ADDR + 32)	// frame 03 byte 38
#define EE_POWER_ONS (JK_DEVINFO_ADDR + 36)	// frame 03 byte 42
#define SAVE_S       3600

static bool started;
static uint32_t count;		// records written in all
static uint32_t base_s;		// the run clock at uptime 0
static uint32_t saved_s;
static uint32_t power_ons;
static uint32_t clock_base;	// the app's clock at uptime 0
static bool clock_valid;


static uint32_t uptime_s()
{
	return xTaskGetTickCount() / configTICK_RATE_HZ;
}


static uint32_t get_u32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}


static void put_u32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}


/* A saved u32, 0 if never written (ff) or unreadable */
static uint32_t read_u32(uint16_t addr)
{
	uint8_t b[4];
	if (!eeprom_read(addr, b, 4))
		return 0;
	uint32_t v = get_u32(b);
	return v == 0xffffffffu ? 0 : v;
}


uint32_t syslog_run_s()
{
	// Wraps around (base below the uptime): still the sum
	return base_s + uptime_s();
}


uint32_t syslog_power_ons()
{
	return power_ons;
}


void syslog_start()
{
	if (started)
		return;
	started = true;

	// The log as left: kept only if the header matches (the original's,
	// from before this firmware, too)
	uint32_t newest = 0;
	uint8_t h[5];
	count = 0;
	if (eeprom_read(EE_LOG, h, 5)) {
		uint32_t c = get_u32(h);
		uint8_t r[5];
		if (c && c != 0xffffffffu && h[4] == (c - 1) % SYSLOG_RECORDS
		    && eeprom_read(EE_RECORDS + h[4] * 5, r, 5)) {
			count = c;
			newest = get_u32(r);
		}
	}

	uint32_t run = read_u32(EE_RUN);
	if (count && newest >= run)
		run = newest + 1;
	base_s = run - uptime_s();
	saved_s = run;

	power_ons = read_u32(EE_POWER_ONS) + 1;
	uint8_t b[4];
	put_u32(b, power_ons);
	eeprom_write(EE_POWER_ONS, b, 4);

	log_printf("syslog: %lu records, run time %lu s, start %lu", (unsigned long)count,
		(unsigned long)run, (unsigned long)power_ons);
	syslog_event(ev::POWER_ON);
}


static const char *name(uint8_t code, int &cell)
{
	static const struct { uint8_t code; const char *name; } NAMES[] = {
		{ ev::POWER_ON, "power on" },
		{ ev::POWEROFF_LOW, "power off: power-off voltage" },
		{ ev::CHG_SWITCH_OFF, "charge switch off" }, { ev::CHG_SWITCH_ON, "charge switch on" },
		{ ev::DSG_SWITCH_OFF, "discharge switch off" }, { ev::DSG_SWITCH_ON, "discharge switch on" },
		{ ev::MOS_OT, "MOS OTP" }, { ev::MOS_OT_END, "MOS OTP released" },
		{ ev::AUX_LOST, "coprocessor communication abnormal" },
		{ ev::AUX_BACK, "coprocessor communication restored" },
		{ ev::CELL_OVP_END, "cell OVP released" },
		{ ev::CHG_OC, "charge OCP" }, { ev::CHG_OC_END, "charge OCP released" },
		{ ev::CHG_SC, "charge short circuit" }, { ev::CHG_SC_END, "charge short circuit released" },
		{ ev::CHG_OT, "charge OTP" }, { ev::CHG_OT_END, "charge OTP released" },
		{ ev::CHG_UT, "charge UTP" }, { ev::CHG_UT_END, "charge UTP released" },
		{ ev::CELL_UVP_END, "cell UVP released" },
		{ ev::DSG_OC, "discharge OCP" }, { ev::DSG_OC_END, "discharge OCP released" },
		{ ev::SCP, "short circuit" }, { ev::SCP_END, "short circuit released" },
		{ ev::DSG_OT, "discharge OTP" }, { ev::DSG_OT_END, "discharge OTP released" },
		{ ev::POWEROFF_CMD, "power off: command" },
		{ ev::POWEROFF_BUTTON, "power off: button" },
		{ ev::SMART_SLEEP, "smart sleep" },
		{ ev::CHG_MOS_BAD, "charge MOSFETs not normal" },
		{ ev::DSG_MOS_BAD, "discharge MOSFETs not normal" },
		{ ev::SCP_LOCKED, "SCP release failed" },
		{ ev::PRESET, "preset Li-ion" }, { ev::PRESET + 1, "preset LiFePO4" },
		{ ev::PRESET + 2, "preset LTO" },
	};
	cell = -1;
	if (code >= ev::CELL_UVP) {
		cell = code - ev::CELL_UVP;
		return "cell UVP";
	}
	if (code >= ev::CELL_OVP && code < ev::CELL_OVP + 32) {
		cell = code - ev::CELL_OVP;
		return "cell OVP";
	}
	for (auto &n : NAMES)
		if (n.code == code)
			return n.name;
	return "?";
}


/* Writes and reads back */
static bool write_checked(uint16_t addr, const uint8_t *b, int n)
{
	uint8_t back[5];
	return eeprom_write(addr, b, n) && eeprom_read(addr, back, n) && !memcmp(b, back, n);
}


/* The record first; the header only once the record is there, so it never
 * names a slot holding an old or half-written record. A record that
 * didn't take is dropped (its slot is written again by the next event) */
void syslog_event(uint8_t code)
{
	syslog_start();
	uint8_t slot = (uint8_t)(count % SYSLOG_RECORDS);
	uint8_t r[5];
	put_u32(r, syslog_run_s());
	r[4] = code;
	const char *failed = nullptr;
	if (!write_checked(EE_RECORDS + slot * 5, r, 5)) {
		failed = " (EEPROM write failed, dropped)";
	} else {
		++count;
		uint8_t h[5];
		put_u32(h, count);
		h[4] = slot;
		if (!write_checked(EE_LOG, h, 5))
			failed = " (EEPROM header write failed)";
	}
	int cell;
	const char *n = name(code, cell);
	if (cell >= 0)
		log_printf("syslog: 0x%02x %s, cell %d%s", code, n, cell + 1, failed ? failed : "");
	else
		log_printf("syslog: 0x%02x %s%s", code, n, failed ? failed : "");
}


bool syslog_read(uint8_t out[SYSLOG_FRAME])
{
	syslog_start();
	memset(out, 0, SYSLOG_FRAME);
	if (!count)
		return true;
	return eeprom_read(EE_LOG, out, SYSLOG_FRAME);
}


bool syslog_clock_due()
{
	return started && syslog_run_s() - saved_s >= SAVE_S;
}


void syslog_save_clock(bool now)
{
	if (!started)
		return;
	uint32_t run = syslog_run_s();
	if (!now && run - saved_s < SAVE_S)
		return;
	uint8_t b[4];
	put_u32(b, run);
	if (eeprom_write(EE_RUN, b, 4))
		saved_s = run;
}


void clock_set(uint32_t s2020)
{
	clock_base = s2020 - uptime_s();
	clock_valid = true;
}


bool clock_get(uint32_t &s2020)
{
	s2020 = clock_base + uptime_s();
	return clock_valid;
}


/* Seconds since 2020-01-01 as a date (proleptic Gregorian, days to y/m/d) */
static void print_date(uint32_t s)
{
	int32_t z = (int32_t)(s / 86400) + 18262 + 719468;	// 2020-01-01 = day 18262
	int32_t era = z / 146097;
	uint32_t doe = (uint32_t)(z - era * 146097);
	uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	uint32_t mp = (5 * doy + 2) / 153;
	uint32_t d = doy - (153 * mp + 2) / 5 + 1;
	uint32_t m = mp < 10 ? mp + 3 : mp - 9;
	uint32_t y = yoe + (uint32_t)era * 400 + (m <= 2);
	uint32_t t = s % 86400;
	console_printf("%04lu-%02lu-%02lu %02lu:%02lu:%02lu", (unsigned long)y, (unsigned long)m,
		(unsigned long)d, (unsigned long)(t / 3600), (unsigned long)(t / 60 % 60),
		(unsigned long)(t % 60));
}


/* Console, under hw_lock() */
void syslog_command(int, char **)
{
	uint8_t f[SYSLOG_FRAME];
	if (!syslog_read(f)) {
		console_printf("syslog: EEPROM read failed\r\n");
		return;
	}
	uint32_t c = get_u32(f), now = syslog_run_s(), clk;
	bool have_clock = clock_get(clk);
	console_printf("%lu records in all, run time %lu s, start %lu", (unsigned long)c,
		(unsigned long)now, (unsigned long)power_ons);
	if (have_clock) {
		console_printf(", clock ");
		print_date(clk);
	}
	console_printf("\r\n");
	int n = c < SYSLOG_RECORDS ? (int)c : SYSLOG_RECORDS;
	for (int k = 0; k < n; ++k) {
		int slot = (int)((c - 1 - k) % SYSLOG_RECORDS);
		const uint8_t *r = f + 5 + slot * 5;
		uint32_t t = get_u32(r);
		uint32_t ago = now >= t ? now - t : 0;
		console_printf("  %8lu s  ", (unsigned long)t);
		if (have_clock && clk >= ago)
			print_date(clk - ago);
		else
			console_printf("%lu d %02lu:%02lu:%02lu ago", (unsigned long)(ago / 86400),
				(unsigned long)(ago / 3600 % 24), (unsigned long)(ago / 60 % 60),
				(unsigned long)(ago % 60));
		int cell;
		const char *nm = name(r[4], cell);
		if (cell >= 0)
			console_printf("  0x%02x %s, cell %d\r\n", r[4], nm, cell + 1);
		else
			console_printf("  0x%02x %s\r\n", r[4], nm);
	}
}
