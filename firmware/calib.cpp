#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <FreeRTOS.h>
#include <task.h>

#include <libopencm3/stm32/flash.h>

#include "adc.h"
#include "settings.h"
#include "aux.h"
#include "board.h"
#include "calib.h"
#include "cells.h"
#include "console.h"
#include "eeprom.h"
#include "log.h"
#include "update.h"	// FACTORY_ADDR

#define EE_VREF     0x24a
#define EE_MARKER   0x5a
// The board's ADC reference range (board.h), else the 40 A board's
#ifndef BOARD_VREF_MIN
#define BOARD_VREF_MIN     2.95f
#define BOARD_VREF_MAX     3.05f
#define BOARD_VREF_DEFAULT 3.0f
#endif
#ifndef BOARD_CURRENT_STOCK_CAL
#define BOARD_CURRENT_STOCK_CAL 0	// the 40 A board's aux_counts_ma()
#endif
#define VREF_MIN    BOARD_VREF_MIN
#define VREF_MAX    BOARD_VREF_MAX
#define VREF_DEFAULT BOARD_VREF_DEFAULT

#define EE_ICAL     0x380
#define ICAL_MIN    5000
#define ICAL_MAX    20000

static volatile uint16_t ical[2] = { 10000, 10000 };	// charge, discharge
static const char *ical_source = "default";

static bool loaded;
static float vref = VREF_DEFAULT;
static const char *source = "default";


static void load()
{
	uint8_t b[5];
	loaded = true;
	vref = VREF_DEFAULT;
	source = "default (EEPROM no answer)";
	if (!eeprom_read(EE_VREF, b, sizeof b))
		return;

	float v;
	memcpy(&v, b + 1, sizeof v);
	if (b[0] != EE_MARKER || !(v >= VREF_MIN && v <= VREF_MAX)) {
		source = "default (EEPROM value invalid)";
		return;
	}
	vref = v;
	source = "EEPROM";
}


const char *calib_source()
{
	calib_vref();
	return source;
}


float calib_vref()
{
	if (!loaded)
		load();
	return vref;
}


uint16_t calib_current_factor(bool charge)
{
	return ical[charge ? 0 : 1];
}


#if BOARD_CURRENT_STOCK_CAL
/*
 * The original V21.02's current scale (JK_B1A8S10P, FUN_080146d4) on the
 * factory block it checks at start (FUN_08005c20): EEPROM 0x24f = 0x5a,
 * from 0x250: u8 sum, u8 flags, u16 factor charge low, charge, discharge
 * low, discharge (10000 = 1.0), u8 zero offset charge, discharge
 * (counts). The sum: the flags, the four u16 and the two offsets, low
 * byte. Bad marker or sum: no flags, factors 1.0, no offsets; a factor
 * outside 8000..12000: 1.0; an offset over 30: 0.
 *
 * Flags: 0x10 subtract the offsets; 0x01 / 0x04 the low factor under 40
 * counts (after the offset), charge / discharge.
 * charge mA = counts x factor x 40 / 10000, discharge x 80.
 *
 * Read only: the factory's. This firmware's factors (EEPROM 0x380) and tables scale
 * on top of this as on the 40 A board's aux_counts_ma().
 */
#define EE_STOCK_ICAL 0x24f
#define STOCK_LOW_COUNTS 40

struct StockCal
{
	uint8_t flags;
	uint16_t k[4];		// charge low, charge, discharge low, discharge
	uint8_t off[2];		// charge, discharge
};
static volatile StockCal stock = { 0, { 10000, 10000, 10000, 10000 }, { 0, 0 } };
static const char *stock_source = "default";
static bool stock_valid;


static void load_stock()
{
	uint8_t b[13];
	if (!eeprom_read(EE_STOCK_ICAL, b, sizeof b))
		return;		// keep what's loaded, as below
	StockCal c = { 0, { 10000, 10000, 10000, 10000 }, { 0, 0 } };
	const uint8_t *p = b + 1;
	uint32_t sum = p[1] + p[10] + p[11];
	for (int i = 0; i < 4; ++i)
		sum += (uint16_t)(p[2 + i * 2] | p[3 + i * 2] << 8);
	if (b[0] != EE_MARKER || (uint8_t)sum != p[0]) {
		stock_source = "default (EEPROM 0x24f invalid)";
		stock_valid = false;
	} else {
		c.flags = p[1];
		for (int i = 0; i < 4; ++i) {
			uint16_t k = (uint16_t)(p[2 + i * 2] | p[3 + i * 2] << 8);
			c.k[i] = k >= 8000 && k <= 12000 ? k : 10000;
		}
		c.off[0] = p[10] <= 30 ? p[10] : 0;
		c.off[1] = p[11] <= 30 ? p[11] : 0;
		stock_source = "factory, EEPROM 0x24f";
		stock_valid = true;
	}
	taskENTER_CRITICAL();
	stock.flags = c.flags;
	for (int i = 0; i < 4; ++i)
		stock.k[i] = c.k[i];
	stock.off[0] = c.off[0];
	stock.off[1] = c.off[1];
	taskEXIT_CRITICAL();
}


/* Counts to mA before the factor: RAM only */
static uint32_t counts_ma(bool charge, uint32_t raw)
{
	int d = charge ? 0 : 1;
	taskENTER_CRITICAL();
	uint8_t flags = stock.flags, off = stock.off[d];
	uint16_t low = stock.k[d * 2], high = stock.k[d * 2 + 1];
	taskEXIT_CRITICAL();
	if (flags & 0x10)
		raw = raw > off ? raw - off : 0;
	uint16_t k = (flags & (charge ? 0x01 : 0x04)) && raw < STOCK_LOW_COUNTS ? low : high;
	return (uint32_t)((uint64_t)raw * k * (charge ? 40 : 80) / 10000);
}
#else
static uint32_t counts_ma(bool, uint32_t raw)
{
	return aux_counts_ma(raw);
}
#endif


void calib_load_current()
{
	uint8_t b[6];
#if BOARD_CURRENT_STOCK_CAL
	load_stock();
#endif
	// Unreadable: keep what's loaded (the default at start), as protection
	// keeps its settings
	if (!eeprom_read(EE_ICAL, b, sizeof b))
		return;
	ical[0] = ical[1] = 10000;
	ical_source = "default";
	if (b[0] != EE_MARKER || (uint8_t)(b[1] + b[2] + b[3] + b[4]) != b[5])
		return;
	uint16_t c = (uint16_t)(b[1] | b[2] << 8), d = (uint16_t)(b[3] | b[4] << 8);
	if (c < ICAL_MIN || c > ICAL_MAX || d < ICAL_MIN || d > ICAL_MAX) {
		ical_source = "default (EEPROM value invalid)";
		return;
	}
	ical[0] = c;
	ical[1] = d;
	ical_source = "EEPROM";
}



static bool save_current()
{
	uint8_t b[6] = { EE_MARKER, (uint8_t)ical[0], (uint8_t)(ical[0] >> 8),
		(uint8_t)ical[1], (uint8_t)(ical[1] >> 8), 0 };
	b[5] = (uint8_t)(b[1] + b[2] + b[3] + b[4]);
	uint8_t back[6];
	return eeprom_write(EE_ICAL, b, sizeof b) && eeprom_read(EE_ICAL, back, sizeof back)
		&& !memcmp(b, back, sizeof b);
}


bool calib_current_ma(uint32_t measured_ma, const char *&why)
{
	AuxCurrent c;
	if (!aux_current(c)) {
		why = "no current reading (aux chip)";
		return false;
	}
	bool charge = c.ma > 0;
	uint32_t raw = charge ? c.charge_raw : c.discharge_raw;
	if (c.ma == 0 || raw < CAL_MIN_COUNTS) {
		why = "too little current flowing (at least 10 counts, 0.8 A)";
		return false;
	}
	uint32_t base = counts_ma(charge, raw);
	if (!base) {
		why = "no current from these counts (the factory offset)";
		return false;
	}
	uint32_t f = (uint32_t)((uint64_t)measured_ma * 10000 / base);
	if (f < ICAL_MIN || f > ICAL_MAX) {
		why = "factor outside 0.5..2.0";
		return false;
	}
	uint16_t old = ical[charge ? 0 : 1];
	ical[charge ? 0 : 1] = (uint16_t)f;
	if (!save_current()) {
		ical[charge ? 0 : 1] = old;
		why = "EEPROM write failed";
		return false;
	}
	ical_source = "calibrated";
	log_printf("cal: %s current %lu counts = %lu mA, factor %lu", charge ? "charge" : "discharge",
		(unsigned long)raw, (unsigned long)measured_ma, (unsigned long)f);
	return true;
}


/*
 * Current tables (tools/jk-cal-current.py): per direction up to TABLE_MAX
 * points (counts x 10, mA), counts ascending; mA linear between them.
 * Past the ends: the slope of a least-squares line through all the
 * points, from the end point (a short table, e.g. only up to 2 A, then
 * doesn't scale the high currents by one noisy segment).
 *
 * Two places, the first with a table wins, then the factor:
 * - user: EEPROM 0x400 (charge) / 0x480 (discharge): 0x5a, n, n x (u16
 *   counts x 10, u32 mA), sum of the bytes from n on
 * - factory: MCU flash, the last page (FACTORY_ADDR, outside the
 *   application, kept by updates): FactoryPage below
 */
#define TABLE_MAX CAL_TABLE_MAX
#define EE_TABLE  0x400
#define EE_SHARE  0x470		// 0x5a, share (calib_share), ~share
#define FACTORY_MAGIC 0x4643424a	// "JBCF"

typedef CalPoint Point;

struct Table
{
	Point p[TABLE_MAX];
	uint8_t n;
	int32_t slope;		// mA per 1000 counts x 10, the fit
};

/* As stored in the flash page */
struct FactoryPage
{
	uint32_t magic;
	uint8_t n[2];
	uint16_t pad;
	struct {
		uint16_t c10;
		uint16_t pad;
		uint32_t ma;
	} p[2][TABLE_MAX];
	uint32_t sum;		// of the words before it
};

static Table user[2], factory[2];	// 0 charge, 1 discharge
static Table shared;			// the other direction's, scaled
static const Table *active[2];		// these: in a critical section
static uint8_t share;			// 0 off, 1 charge's for both, 2 discharge's
static bool tables_loaded;
static Point stage[TABLE_MAX];		// being built from the console
static uint8_t stage_n;
static int stage_dir = -1;


static void fit(Table &t)
{
	int64_t n = t.n, sx = 0, sy = 0, sxx = 0, sxy = 0;
	for (int k = 0; k < t.n; ++k) {
		int64_t x = t.p[k].c10, y = t.p[k].ma;
		sx += x;
		sy += y;
		sxx += x * x;
		sxy += x * y;
	}
	int64_t den = n * sxx - sx * sx;
	t.slope = den ? (int32_t)((n * sxy - sx * sy) * 1000 / den) : 0;
}


/* Fills t from points; false if they don't make a table. Its buffer and
 * scaled()'s are static to spare the stacks: all under hw_lock() */
static bool make(Table &t, const Point *p, int n)
{
	if (n < 2 || n > TABLE_MAX)
		return false;
	for (int k = 1; k < n; ++k)
		if (p[k].c10 <= p[k - 1].c10 || p[k].ma < p[k - 1].ma)
			return false;
	static Table x;
	memset(&x, 0, sizeof x);
	memcpy(x.p, p, n * sizeof *p);
	x.n = (uint8_t)n;
	fit(x);
	t = x;
	return true;
}


/* Direction from's mA to the other's, at the same counts */
static uint32_t scale_ma(int from, uint32_t ma)
{
	uint32_t k = calib_ratio();
	return (uint32_t)(from ? (uint64_t)ma * 10000 / k : (uint64_t)ma * k / 10000);
}


/* t's points of direction from, for the other */
static bool scaled(Table &out, const Table &t, int from)
{
	static Point p[TABLE_MAX];
	for (int k = 0; k < t.n; ++k)
		p[k] = { t.p[k].c10, scale_ma(from, t.p[k].ma) };
	return make(out, p, t.n);
}


/* What's in use, after any table or the share changed. In one critical
 * section with the change itself (install) */
static void choose()
{
	for (int d = 0; d < 2; ++d)
		active[d] = user[d].n >= 2 ? &user[d] : factory[d].n >= 2 ? &factory[d] : nullptr;
	if (share && active[share - 1] && scaled(shared, *active[share - 1], share - 1))
		active[2 - share] = &shared;
}


/* t becomes table where (user / factory): readers see the old or the new */
static void install(Table &where, const Table &t)
{
	taskENTER_CRITICAL();
	where = t;
	choose();
	taskEXIT_CRITICAL();
}


static void load_table(int d)
{
	uint8_t b[2 + TABLE_MAX * 6 + 1];
	Table t = {};
	int n = 0;
	if (eeprom_read(EE_TABLE + d * 0x80, b, 2) && b[0] == EE_MARKER && b[1] >= 2 && b[1] <= TABLE_MAX)
		n = b[1];
	int len = 2 + n * 6 + 1;
	if (n && eeprom_read(EE_TABLE + d * 0x80, b, len)) {
		uint8_t sum = 0;
		for (int k = 1; k < len - 1; ++k)
			sum += b[k];
		if (sum == b[len - 1]) {
			Point p[TABLE_MAX];
			for (int k = 0; k < n; ++k) {
				const uint8_t *q = b + 2 + k * 6;
				p[k].c10 = (uint16_t)(q[0] | q[1] << 8);
				p[k].ma = q[2] | q[3] << 8 | q[4] << 16 | (uint32_t)q[5] << 24;
			}
			make(t, p, n);
		}
	}
	install(user[d], t);
}


static void load_share()
{
	uint8_t b[3], v = 0;
	if (eeprom_read(EE_SHARE, b, sizeof b) && b[0] == EE_MARKER && b[1] <= 2 && b[2] == (uint8_t)~b[1])
		v = b[1];
	taskENTER_CRITICAL();
	share = v;
	choose();
	taskEXIT_CRITICAL();
}


static uint32_t page_sum(const FactoryPage &f)
{
	const uint32_t *w = (const uint32_t *)&f;
	uint32_t sum = 0;
	for (size_t k = 0; k < offsetof(FactoryPage, sum) / 4; ++k)
		sum += w[k];
	return sum;
}


static void load_factory()
{
	const FactoryPage &f = *(const FactoryPage *)FACTORY_ADDR;
	for (int d = 0; d < 2; ++d) {
		Table t = {};
		if (f.magic == FACTORY_MAGIC && f.sum == page_sum(f) && f.n[d] <= TABLE_MAX) {
			Point p[TABLE_MAX];
			for (int k = 0; k < f.n[d]; ++k)
				p[k] = { f.p[d][k].c10, f.p[d][k].ma };
			make(t, p, f.n[d]);
		}
		install(factory[d], t);
	}
}


/* Writes direction d's points (n 0: none) into the flash page, keeping
 * the other's */
static bool save_factory(int d, const Point *p, int n)
{
	FactoryPage f;
	const FactoryPage &old = *(const FactoryPage *)FACTORY_ADDR;
	if (old.magic == FACTORY_MAGIC && old.sum == page_sum(old))
		f = old;
	else
		memset(&f, 0, sizeof f);
	f.magic = FACTORY_MAGIC;
	f.n[d] = (uint8_t)n;
	for (int k = 0; k < TABLE_MAX; ++k) {
		f.p[d][k].c10 = k < n ? p[k].c10 : 0;
		f.p[d][k].pad = 0;
		f.p[d][k].ma = k < n ? p[k].ma : 0;
	}
	f.pad = 0;
	f.sum = page_sum(f);

	const uint16_t *h = (const uint16_t *)&f;
	flash_unlock();
	flash_erase_page(FACTORY_ADDR);
	for (size_t k = 0; k < sizeof f / 2; ++k)
		flash_program_half_word(FACTORY_ADDR + k * 2, h[k]);
	flash_lock();
	return !memcmp((const void *)FACTORY_ADDR, &f, sizeof f);
}


void calib_load_tables()
{
	if (tables_loaded)
		return;
	tables_loaded = true;
	load_factory();
	load_table(0);
	load_table(1);
	load_share();
}


/* raw counts on the table */
static uint32_t table_ma(const Table &t, uint32_t raw)
{
	int n = t.n;
	int32_t x = (int32_t)raw * 10;
	int64_t y;
	if (x <= t.p[0].c10) {
		y = (int64_t)t.p[0].ma - (int64_t)t.slope * (t.p[0].c10 - x) / 1000;
	} else if (x >= t.p[n - 1].c10) {
		y = (int64_t)t.p[n - 1].ma + (int64_t)t.slope * (x - t.p[n - 1].c10) / 1000;
	} else {
		int i = 0;
		while (x > t.p[i + 1].c10)
			++i;
		int32_t x0 = t.p[i].c10, x1 = t.p[i + 1].c10;
		int32_t y0 = (int32_t)t.p[i].ma, y1 = (int32_t)t.p[i + 1].ma;
		y = y0 + (int64_t)(y1 - y0) * (x - x0) / (x1 - x0);
	}
	return y < 0 ? 0 : (uint32_t)y;
}


uint32_t calib_counts_ma(bool charge, uint32_t raw)
{
	if (!raw)
		return 0;
	int d = charge ? 0 : 1;
	// Tables are measured from 2 counts on: count 1 from its own
	// measurement (aux.h), not extrapolated
	if (raw > 1) {
		// An app may be changing the table: not in the middle of this. No
		// copy, the aux task's stack is small
		taskENTER_CRITICAL();
		const Table *t = active[d];
		uint32_t ma = t ? table_ma(*t, raw) : 0;
		taskEXIT_CRITICAL();
		if (t)
			return ma;
	}
	return (uint32_t)((uint64_t)counts_ma(charge, raw) * ical[d] / 10000);
}


static bool save_table(int d, const Point *p, int n)
{
	uint8_t b[2 + TABLE_MAX * 6 + 1];
	b[0] = EE_MARKER;
	b[1] = (uint8_t)n;
	for (int k = 0; k < n; ++k) {
		uint8_t *q = b + 2 + k * 6;
		q[0] = (uint8_t)p[k].c10;
		q[1] = (uint8_t)(p[k].c10 >> 8);
		q[2] = (uint8_t)p[k].ma;
		q[3] = (uint8_t)(p[k].ma >> 8);
		q[4] = (uint8_t)(p[k].ma >> 16);
		q[5] = (uint8_t)(p[k].ma >> 24);
	}
	int len = 2 + n * 6 + 1;
	uint8_t sum = 0;
	for (int k = 1; k < len - 1; ++k)
		sum += b[k];
	b[len - 1] = sum;
	uint8_t back[sizeof b];
	return eeprom_write(EE_TABLE + d * 0x80, b, len) && eeprom_read(EE_TABLE + d * 0x80, back, len)
		&& !memcmp(b, back, len);
}


static void print_one(const char *what, const Table &t, bool used)
{
	console_printf("  %s: ", what);
	if (t.n < 2) {
		console_printf("none\r\n");
		return;
	}
	long s = t.slope;
	console_printf("%u points, past the ends %ld.%02ld mA a count%s\r\n", t.n, s / 100, (s < 0 ? -s : s) % 100,
		used ? "  (in use)" : "");
	for (int k = 0; k < t.n; ++k)
		console_printf("    %u.%u counts = %lu mA\r\n", t.p[k].c10 / 10, t.p[k].c10 % 10,
			(unsigned long)t.p[k].ma);
}


static void print_table(int d)
{
	const Table *a = active[d];
	console_printf("%s:%s\r\n", d ? "discharge" : "charge", a ? "" : " the factor (no table)");
	if (a == &shared)
		print_one(d ? "from charge" : "from discharge", shared, true);
	print_one("user (EEPROM)", user[d], a == &user[d]);
	print_one("factory (flash)", factory[d], a == &factory[d]);
	if (!a)
		console_printf("  factor %u\r\n", ical[d]);
}


uint32_t calib_ratio()
{
	uint32_t c = counts_ma(true, 1000);
	uint32_t k = c ? (uint32_t)((uint64_t)counts_ma(false, 1000) * 10000 / c) : 0;
	return k ? k : 10000;
}


int calib_table_get(bool charge, CalPoint p[CAL_TABLE_MAX], uint8_t &src)
{
	int d = charge ? 0 : 1, n = 0;
	const Table *a = active[d];
	src = !a ? CAL_SRC_FACTOR : a == &user[d] ? CAL_SRC_USER : a == &factory[d] ? CAL_SRC_FACTORY : CAL_SRC_OTHER;
	if (a) {
		n = a->n;
		memcpy(p, a->p, n * sizeof *p);
	}
	return n;
}


bool calib_table_user(bool charge)
{
	return user[charge ? 0 : 1].n >= 2;
}


bool calib_table_factory(bool charge)
{
	return factory[charge ? 0 : 1].n >= 2;
}


bool calib_jk_factory()
{
#if BOARD_CURRENT_STOCK_CAL
	return stock_valid;
#else
	return false;
#endif
}


bool calib_builtin()
{
	return !BOARD_CURRENT_STOCK_CAL;
}


uint8_t calib_share()
{
	return share;
}


bool calib_share_set(uint32_t v, const char *&why)
{
	if (v > 2) {
		why = "share 0..2";
		return false;
	}
	if (v && user[v - 1].n < 2 && factory[v - 1].n < 2) {
		why = "that direction has no table to share";
		return false;
	}
	uint8_t b[3] = { EE_MARKER, (uint8_t)v, (uint8_t)~v }, back[3];
	if (!eeprom_write(EE_SHARE, b, sizeof b) || !eeprom_read(EE_SHARE, back, sizeof back)
	    || memcmp(b, back, sizeof b)) {
		why = "EEPROM write failed";
		return false;
	}
	load_share();
	log_printf("cal: current table %s", v ? v == 1 ? "of charge for both" : "of discharge for both" : "per direction");
	return true;
}


void calib_edit_begin(bool charge, bool empty)
{
	uint8_t src;
	stage_dir = charge ? 0 : 1;
	stage_n = empty ? 0 : (uint8_t)calib_table_get(charge, stage, src);
}


bool calib_edit_point(uint32_t c10, uint32_t ma, const char *&why)
{
	if (stage_dir < 0) {
		why = "no edit begun";
		return false;
	}
	if (!c10 || c10 > 65535 || ma > 200000) {
		why = "counts x 10 1..65535, mA 0..200000";
		return false;
	}
	int k = 0;
	while (k < stage_n && stage[k].c10 < c10)
		++k;
	if (k == stage_n || stage[k].c10 != c10) {
		if (stage_n >= TABLE_MAX) {
			why = "at most 16 points";
			return false;
		}
		// Kept ascending by counts
		memmove(stage + k + 1, stage + k, (stage_n - k) * sizeof *stage);
		++stage_n;
	}
	stage[k] = { (uint16_t)c10, ma };
	return true;
}


bool calib_edit_delete(uint32_t c10, const char *&why)
{
	for (int k = 0; stage_dir >= 0 && k < stage_n; ++k)
		if (stage[k].c10 == c10) {
			--stage_n;
			memmove(stage + k, stage + k + 1, (stage_n - k) * sizeof *stage);
			return true;
		}
	why = stage_dir < 0 ? "no edit begun" : "no point at these counts";
	return false;
}


/* The staged points make a table */
static bool stage_ok(const char *&why)
{
	Table t;
	if (stage_dir < 0)
		why = "no edit begun";
	else if (stage_n < 2)
		why = "at least 2 points";
	else if (!make(t, stage, stage_n))
		why = "mA must rise with the counts";
	else
		return true;
	return false;
}


bool calib_edit_save(bool charge, const char *&why)
{
	if (!stage_ok(why))
		return false;
	int d = charge ? 0 : 1;
	if (d != stage_dir) {
		why = "the other direction is being edited";
		return false;
	}
	if (!save_table(d, stage, stage_n)) {
		load_table(d);		// whatever is there now
		why = "EEPROM write failed";
		return false;
	}
	load_table(d);
	stage_dir = -1;
	log_printf("cal: %s current table, %d points, user", d ? "discharge" : "charge", stage_n);
	return true;
}


bool calib_table_off(bool charge, const char *&why)
{
	int d = charge ? 0 : 1;
	uint8_t z = 0xff;
	bool ok = eeprom_write(EE_TABLE + d * 0x80, &z, 1);
	load_table(d);
	if (!ok || user[d].n) {
		why = "EEPROM write failed";
		return false;
	}
	log_printf("cal: %s user current table off", d ? "discharge" : "charge");
	return true;
}


bool calib_table_copy(bool to_charge, const char *&why)
{
	int from = to_charge ? 1 : 0;
	uint8_t src;
	int n = calib_table_get(!to_charge, stage, src);
	if (!n || src == CAL_SRC_OTHER) {
		stage_dir = -1;
		why = "the other direction has no table of its own";
		return false;
	}
	for (int k = 0; k < n; ++k)
		stage[k].ma = scale_ma(from, stage[k].ma);
	stage_dir = to_charge ? 0 : 1;
	stage_n = (uint8_t)n;
	return calib_edit_save(to_charge, why);
}


#define TABLE_USAGE "cal table [charge|discharge clear | edit | add <counts x 10> <mA> | del <counts x 10> | save | off | copy | factory | factory off]\r\n"

/* cal table [charge|discharge ...]: staged points to the EEPROM (user) or
 * to the flash (factory) */
static void table_command(int argc, char **argv)
{
	if (argc == 2) {
		print_table(0);
		print_table(1);
		return;
	}
	int d = !strcmp(argv[2], "charge") ? 0 : !strcmp(argv[2], "discharge") ? 1 : -1;
	const char *op = argc >= 4 ? argv[3] : "";
	const char *dir = d ? "discharge" : "charge";
	const char *why = nullptr;
	if (d < 0 || !*op) {
		console_printf(TABLE_USAGE);
		return;
	}
	bool add = !strcmp(op, "add") && argc == 6, del = !strcmp(op, "del") && argc == 5;
	bool to_flash = !strcmp(op, "factory") && argc == 4;
	if ((add || del || to_flash || !strcmp(op, "save")) && stage_dir != d) {
		console_printf("refused: start with cal table %s clear (or edit)\r\n", dir);
		return;
	}
	if (!strcmp(op, "clear")) {
		calib_edit_begin(d == 0, true);
		console_printf("table %s: cleared\r\n", dir);
	} else if (!strcmp(op, "edit")) {
		calib_edit_begin(d == 0, false);
		console_printf("table %s: editing its %u points\r\n", dir, stage_n);
	} else if (add) {
		if (calib_edit_point(strtoul(argv[4], nullptr, 10), strtoul(argv[5], nullptr, 10), why))
			console_printf("table %s: point %u added\r\n", dir, stage_n);
	} else if (del) {
		if (calib_edit_delete(strtoul(argv[4], nullptr, 10), why))
			console_printf("table %s: %u points left\r\n", dir, stage_n);
	} else if (!strcmp(op, "save")) {
		if (calib_edit_save(d == 0, why))
			print_table(d);
	} else if (to_flash) {
		if (!stage_ok(why)) {
			// why says it
		} else if (!save_factory(d, stage, stage_n)) {
			why = "flash write failed";
		} else {
			load_factory();
			stage_dir = -1;
			log_printf("cal: %s current table, %d points, factory", dir, stage_n);
			print_table(d);
		}
	} else if (!strcmp(op, "off")) {
		if (calib_table_off(d == 0, why))
			print_table(d);
	} else if (!strcmp(op, "copy")) {
		if (calib_table_copy(d == 0, why))
			print_table(d);
	} else if (!strcmp(op, "factory") && argc == 5 && !strcmp(argv[4], "off")) {
		if (!save_factory(d, nullptr, 0)) {
			why = "flash write failed";
		} else {
			load_factory();
			log_printf("cal: %s factory current table off", dir);
			print_table(d);
		}
	} else {
		console_printf(TABLE_USAGE);
	}
	if (why)
		console_printf("refused: %s\r\n", why);
}


bool calib_current_factor_set(bool charge, uint32_t f, const char *&why)
{
	if (f < ICAL_MIN || f > ICAL_MAX) {
		why = "factor outside 0.5..2.0 (5000..20000)";
		return false;
	}
	uint16_t old = ical[charge ? 0 : 1];
	ical[charge ? 0 : 1] = (uint16_t)f;
	if (!save_current()) {
		ical[charge ? 0 : 1] = old;
		why = "EEPROM write failed";
		return false;
	}
	ical_source = "calibrated";
	log_printf("cal: %s current factor %lu", charge ? "charge" : "discharge", (unsigned long)f);
	return true;
}


bool calib_pack_mv(uint32_t measured_mv, const char *&why)
{
	if (measured_mv < 1000 || measured_mv > 60000) {
		why = "pack voltage outside 1..60 V";
		return false;
	}
	int cells = (int)setting::read(setting::CELL_COUNT);
	bool was = cells_begin();
	uint32_t sum = 0;
	for (int n = 0; n < cells; ++n)
		sum += cell_read_raw_mv(n);
	cells_end(was);
	if (!sum) {
		why = "no cell readings";
		return false;
	}

	float v = calib_vref() * (float)measured_mv / (float)sum;
	if (!(v >= VREF_MIN && v <= VREF_MAX)) {
		why = "new vref outside the board's range (cal shows it): check the wiring";
		return false;
	}
	uint8_t b[5] = { EE_MARKER };
	memcpy(b + 1, &v, sizeof v);
	uint8_t back[5];
	if (!eeprom_write(EE_VREF, b, sizeof b) || !eeprom_read(EE_VREF, back, sizeof back)
	    || memcmp(b, back, sizeof b)) {
		why = "EEPROM write failed";
		return false;
	}
	vref = v;
	source = "calibrated";
	log_printf("cal: cells sum %lu -> %lu mV", (unsigned long)sum, (unsigned long)measured_mv);
	return true;
}


/* Volts with 5 decimals, no float printf */
static void print_vref(const char *what)
{
	uint32_t uv = (uint32_t)(calib_vref() * 1000000.0f + 0.5f);
	console_printf("%s %lu.%06lu V (%s; valid %lu..%lu mV)\r\n", what,
		(unsigned long)(uv / 1000000), (unsigned long)(uv % 1000000), source,
		(unsigned long)(VREF_MIN * 1000.0f + 0.5f), (unsigned long)(VREF_MAX * 1000.0f + 0.5f));
}


static void print_current()
{
#if BOARD_CURRENT_STOCK_CAL
	taskENTER_CRITICAL();
	StockCal c = { stock.flags, { stock.k[0], stock.k[1], stock.k[2], stock.k[3] },
		{ stock.off[0], stock.off[1] } };
	taskEXIT_CRITICAL();
	console_printf("stock scale (%s): flags 0x%02x, charge %u / low %u x 40, discharge %u / low %u"
		" x 80, offsets %u / %u counts\r\n", stock_source, c.flags, c.k[1], c.k[0], c.k[3], c.k[2],
		c.off[0], c.off[1]);
#endif
	console_printf("current factors: charge %u, discharge %u (10000 = 1.0, %s)\r\n",
		ical[0], ical[1], ical_source);
	int32_t ppm;
	int16_t ref;
	aux_tempco(ppm, ref);
	console_printf("temperature drift: %ld ppm/K of the MOS sensor from %d.%d C (%s; cal tempco)\r\n",
		(long)ppm, ref / 10, (ref < 0 ? -ref : ref) % 10,
		ppm == BOARD_CURRENT_TEMPCO_PPM && ref == BOARD_CURRENT_TEMPCO_REF_C * 10 ? "the board's" : "until reboot");
	for (int d = 0; d < 2; ++d) {
		const Table *a = active[d];
		if (a)
			console_printf("%s current: %s table, %u points (cal table)\r\n", d ? "discharge" : "charge",
				a == &shared ? "the other direction's" : a == &user[d] ? "user" : "factory", a->n);
	}
}


/* Runs under hw_lock() (console) */
void cal_command(int argc, char **argv)
{
	const char *why = "";
	if (argc == 1) {
		print_vref("vref");
		console_printf("VDDA from the internal reference %lu mV (for comparison)\r\n",
			(unsigned long)adc_vdda_mv());
		print_current();
		return;
	}
	if (!strcmp(argv[1], "reset")) {
		load();
		calib_load_current();
		print_vref("vref");
		print_current();
		return;
	}
	if (!strcmp(argv[1], "table")) {
		table_command(argc, argv);
		return;
	}
	if (!strcmp(argv[1], "share") && argc == 3) {
		int v = !strcmp(argv[2], "off") ? 0 : !strcmp(argv[2], "charge") ? 1 : !strcmp(argv[2], "discharge") ? 2 : 3;
		if (v == 3)
			console_printf("cal share off|charge|discharge\r\n");
		else if (calib_share_set((uint32_t)v, why))
			print_current();
		else
			console_printf("refused: %s\r\n", why);
		return;
	}
	if (!strcmp(argv[1], "factor") && argc == 4) {
		bool charge = !strcmp(argv[2], "charge");
		if (!charge && strcmp(argv[2], "discharge")) {
			console_printf("cal factor charge|discharge <10000 = 1.0>\r\n");
			return;
		}
		if (calib_current_factor_set(charge, strtoul(argv[3], nullptr, 10), why))
			print_current();
		else
			console_printf("refused: %s\r\n", why);
		return;
	}
	if (!strcmp(argv[1], "tempco") && (argc == 3 || argc == 4)) {
		int32_t ppm;
		int16_t ref;
		aux_tempco(ppm, ref);
		ppm = strtol(argv[2], nullptr, 10);
		if (argc == 4)
			ref = (int16_t)(strtol(argv[3], nullptr, 10) * 10);
		if (ppm < -5000 || ppm > 5000 || ref < -400 || ref > 800) {
			console_printf("cal tempco <ppm/K, -5000..5000> [<reference C, -40..80>]\r\n");
			return;
		}
		aux_tempco_set(ppm, ref);
		print_current();
		return;
	}
	if (!strcmp(argv[1], "current") && argc == 3) {
		unsigned long ma = strtoul(argv[2], nullptr, 10);
		if (calib_current_ma(ma, why))
			print_current();
		else
			console_printf("refused: %s\r\n", why);
		return;
	}

	char *end;
	unsigned long target = strtoul(argv[1], &end, 10);
	if (*end || argc != 2) {
		console_printf("cal [<measured pack mV> | current <measured mA> | factor charge|discharge <f> |"
			" tempco <ppm/K> [<ref C>] | reset]\r\n");
		return;
	}
	if (calib_pack_mv(target, why))
		print_vref("vref");
	else
		console_printf("refused: %s\r\n", why);
}
