#ifndef SETTINGS_H
#define SETTINGS_H

/*
 * The settings block: EEPROM 1 + n * 4, a little-endian u32 each (no
 * checksum). Which words a model has, their ranges, defaults and what the
 * app may do with them: models/<model>/model.h (make MODEL=<model>), as a
 * table of setting::Def. Everything here is worked out from that table at
 * compile time, and checked (static_assert): no code or flash of its own
 * beyond what's used.
 *
 * - setting::Id: the word index by name (setting::CELL_UVP = 1)
 * - read(id[, k]): the EEPROM value, clamped as the table says (k: the
 *   k-th word of a run, e.g. the wire resistances). Under hw_lock()
 * - app_range(code): the app's write command code: its word, range and
 *   order checks
 * - APP_SHOW / APP_COMMANDS: the settings frame's enable flags and the
 *   device info's command support flags
 * - preset(code): the app's battery type presets (PRESETS)
 * - BMS_MODEL and the other BMS_* device info strings
 *
 * The table in docs/settings.md comes from it too: make docs.
 */

#include <stdint.h>

#include "cells.h"
#include "eeprom.h"

namespace setting
{

/* One setting. Fields in this order (designated initializers): */
struct Def
{
	int n;			// word index (an Id)
	const char *name;	// what the app calls it
	const char *unit = "";	// for the docs
	const char *doc = "";	// a longer note for the docs table
	/* The range: app writes outside it are refused, and a read outside it
	 * gives the default. A negative min: compared signed */
	int32_t min = 0, max = 0, def = 0;
	/* A different read clamp, when read_own (e.g. 0 for "none set") */
	bool read_own = false;
	int32_t read_min = 0, read_max = 0, read_def = 0;
	int count = 1;		// a run of words from n (the wire resistances)
	/* false: the app can't write it through the settings table (its own
	 * command, or none) */
	bool app = true;
	/* The app's write command: -1 n + 1 (the app numbers its list, not
	 * the words: past 33 they differ). In the command support flags when
	 * app, or when given */
	int code = -1;
	/* Its field in the app's settings frame list, shown in the app: -1 n
	 * up to 33, none past it */
	int field = -1;
	/* The original's order checks on app writes: the new value must be
	 * under / over that setting (an Id, -1 none) */
	int under = -1, over = -1;
	const char *board = "";	// this board's value, for the docs only
};

/* A battery type preset (the app's cell type, PRESETS): its command and
 * the settings it sets, written together (each other's order checks hold
 * within the preset, so it's not checked against what was there) */
struct PresetValue
{
	int id = -1;		// -1: past the last one
	int32_t v = 0;
};

constexpr int PRESET_MAX = 12;

struct Preset
{
	int code;
	const char *name;
	PresetValue v[PRESET_MAX];
};

}

#include "model.h"

namespace setting
{

/* The settings words: the original's block is 0x124 bytes */
constexpr int WORDS = 0x124 / 4;
constexpr int TABLE_SIZE = sizeof TABLE / sizeof TABLE[0];

/* Word n's table entry, -1: none. A word in two entries: -2 */
struct Index
{
	int8_t at[WORDS];
};

constexpr Index make_index()
{
	Index x {};
	for (int w = 0; w < WORDS; ++w)
		x.at[w] = -1;
	for (int k = 0; k < TABLE_SIZE; ++k)
		for (int w = TABLE[k].n; w < TABLE[k].n + TABLE[k].count; ++w)
			if (w >= 0 && w < WORDS)
				x.at[w] = x.at[w] == -1 ? (int8_t)k : (int8_t)-2;
	return x;
}

constexpr Index INDEX = make_index();

constexpr const Def &def(int id)
{
	return TABLE[INDEX.at[id]];
}

constexpr bool is_signed(const Def &d)
{
	return d.min < 0 || (d.read_own && d.read_min < 0);
}

constexpr int code_of(const Def &d)
{
	return d.code >= 0 ? d.code : d.n + 1;
}

constexpr int field_of(const Def &d)
{
	return d.field >= 0 ? d.field : d.n <= 33 ? d.n : -1;
}

/* In the command support flags: the app writes it, or a code is given */
constexpr bool supported(const Def &d)
{
	return d.app || d.code >= 0;
}

/* The checks, each the n of the first setting that fails (-1: none) */
constexpr int bad_word()
{
	for (const Def &d : TABLE)
		if (d.n < 0 || d.n + d.count > WORDS || d.count < 1)
			return d.n;
	for (int w = 0; w < WORDS; ++w)
		if (INDEX.at[w] == -2)
			return w;
	return -1;
}

constexpr int bad_range()
{
	for (const Def &d : TABLE) {
		if (d.min > d.max || d.def < d.min || d.def > d.max)
			return d.n;
		if (d.read_own && (d.read_min > d.read_max || d.read_def < d.read_min || d.read_def > d.read_max))
			return d.n;
	}
	return -1;
}

constexpr bool known(int id)
{
	return id >= 0 && id < WORDS && INDEX.at[id] >= 0;
}

constexpr int bad_order()
{
	for (const Def &d : TABLE)
		if ((d.under != -1 && !known(d.under)) || (d.over != -1 && !known(d.over)))
			return d.n;
	return -1;
}

constexpr int bad_code()
{
	for (int k = 0; k < TABLE_SIZE; ++k) {
		const Def &d = TABLE[k];
		if (d.app && d.count > 1)
			return d.n;	// a run of words can't be written from the table
		if (!supported(d))
			continue;
		if (code_of(d) < 1 || code_of(d) > 0xff)
			return d.n;
		for (int j = 0; j < k; ++j)
			if (supported(TABLE[j]) && code_of(TABLE[j]) == code_of(d))
				return d.n;
	}
	return -1;
}

constexpr int bad_field()
{
	for (int k = 0; k < TABLE_SIZE; ++k) {
		int f = field_of(TABLE[k]);
		if (f < -1 || f + 1 >= 9 * 8)
			return TABLE[k].n;
		for (int j = 0; j < k && f >= 0; ++j)
			if (field_of(TABLE[j]) == f)
				return TABLE[k].n;
	}
	return -1;
}

static_assert(bad_word() == -1, "a setting's words out of 0..72, or two settings share a word");
static_assert(bad_range() == -1, "a setting's min / max / default out of order");
static_assert(bad_order() == -1, "a setting's under / over names no setting in the table");
static_assert(bad_code() == -1, "an app write command out of 1..255, taken twice, or on a run of words");
static_assert(bad_field() == -1, "an app field out of range or taken twice");


/* read()'s clamps by word: numbers only, so a read with a constant id
 * folds to constants (the table itself, with its names, stays out of
 * flash) */
struct Clamp
{
	uint32_t def, min, max;
	bool sign;
};

struct Clamps
{
	Clamp at[WORDS];
};

constexpr Clamps make_clamps()
{
	Clamps c {};
	for (const Def &d : TABLE)
		for (int w = d.n; w < d.n + d.count; ++w)
			c.at[w] = d.read_own
				? Clamp { (uint32_t)d.read_def, (uint32_t)d.read_min, (uint32_t)d.read_max, is_signed(d) }
				: Clamp { (uint32_t)d.def, (uint32_t)d.min, (uint32_t)d.max, is_signed(d) };
	return c;
}

inline constexpr Clamps CLAMPS = make_clamps();

/* The EEPROM value, clamped (outside the range: the default). Under
 * hw_lock() (eeprom.h) */
inline __attribute__((always_inline)) uint32_t read(Id id, int k = 0)
{
	const Clamp &c = CLAMPS.at[id];
	return eeprom_setting(id + k, c.def, c.min, c.max, c.sign);
}

/* The same, false when the EEPROM didn't answer (v untouched) */
inline __attribute__((always_inline)) bool read(Id id, uint32_t &v, int k = 0)
{
	const Clamp &c = CLAMPS.at[id + k];
	return eeprom_setting_read(id + k, c.def, c.min, c.max, c.sign, v);
}

/* What read() gives for a blank or out-of-range word */
constexpr uint32_t default_of(Id id, int k = 0)
{
	return CLAMPS.at[id + k].def;
}

/* A setting as last read */
struct Kept
{
	uint32_t v;
	bool known;
};

/* read() into s.v, but an EEPROM that doesn't answer keeps the last value
 * read (a transient error mustn't swap a setting for its default); never
 * read yet, the default. False when it didn't answer */
inline bool keep(Id id, Kept &s)
{
	uint32_t v;
	if (read(id, v)) {
		s.v = v;
		s.known = true;
		return true;
	}
	if (!s.known)
		s.v = default_of(id);
	return false;
}

constexpr int count(Id id)
{
	return def(id).count;
}


/* App writes: command code sets word n, in min..max (signed for a
 * negative min), under word under and over word over (-1: none) */
struct __attribute__((packed)) AppRange
{
	uint8_t code, n;
	int32_t min, max;
	int8_t under, over;
};

constexpr int app_count()
{
	int n = 0;
	for (const Def &d : TABLE)
		n += d.app;
	return n;
}

constexpr int APP_COUNT = app_count();

struct AppTable
{
	AppRange r[APP_COUNT];
};

constexpr AppTable make_app_table()
{
	AppTable t {};
	int k = 0;
	for (const Def &d : TABLE)
		if (d.app)
			t.r[k++] = AppRange { (uint8_t)code_of(d), (uint8_t)d.n, d.min, d.max, (int8_t)d.under,
				(int8_t)d.over };
	return t;
}

inline constexpr AppTable APP_TABLE = make_app_table();

/* The app's write command's range, or nullptr */
inline const AppRange *app_range(uint8_t code)
{
	for (const AppRange &a : APP_TABLE.r)
		if (a.code == code)
			return &a;
	return nullptr;
}


/* The app's flags: bit n of b[n / 8] */
template <int N> struct Bits
{
	uint8_t b[N];
};

template <int N> constexpr void set_bit(Bits<N> &x, int n)
{
	x.b[n / 8] |= (uint8_t)(1u << (n % 8));
}

/* The settings frame's enable flags (287): bit field + 1 shows the app's
 * settings field */
constexpr Bits<9> make_show()
{
	Bits<9> x {};
	for (const Def &d : TABLE)
		if (field_of(d) >= 0)
			set_bit(x, field_of(d) + 1);
	for (int n : APP_SHOW_EXTRA)
		set_bit(x, n);
	return x;
}

/* The device info's command support flags (150): bit = the command,
 * editable in the app */
constexpr Bits<32> make_commands()
{
	Bits<32> x {};
	for (const Def &d : TABLE)
		if (supported(d))
			set_bit(x, code_of(d));
	for (int n : APP_COMMANDS_EXTRA)
		set_bit(x, n);
	for (const Preset &p : PRESETS)
		set_bit(x, p.code);
	return x;
}

constexpr bool extras_ok()
{
	for (int n : APP_SHOW_EXTRA)
		if (n < 0 || n >= 9 * 8)
			return false;
	for (int n : APP_COMMANDS_EXTRA)
		if (n < 0 || n > 0xff)
			return false;
	return true;
}

static_assert(extras_ok(), "APP_SHOW_EXTRA: bits 0..71, APP_COMMANDS_EXTRA: 0..255");


/* Presets: each value a setting in its range; each order check of a set
 * value against a setting in the same preset, and holding; the command
 * not a setting's. The n of the first failing setting (or the code), -1 */
constexpr const PresetValue *preset_value(const Preset &p, int id)
{
	for (const PresetValue &x : p.v)
		if (x.id == id)
			return &x;
	return nullptr;
}

constexpr int bad_preset()
{
	for (const Preset &p : PRESETS) {
		if (p.code < 1 || p.code > 0xff)
			return p.code;
		for (const Def &d : TABLE)
			if (supported(d) && code_of(d) == p.code)
				return p.code;
		for (const PresetValue &x : p.v) {
			if (x.id == -1)
				continue;
			if (!known(x.id))
				return x.id;
			const Def &d = def(x.id);
			if (!d.app || x.v < d.min || x.v > d.max)
				return x.id;
			const PresetValue *u = d.under >= 0 ? preset_value(p, d.under) : nullptr;
			const PresetValue *o = d.over >= 0 ? preset_value(p, d.over) : nullptr;
			if ((d.under >= 0 && (!u || x.v >= u->v)) || (d.over >= 0 && (!o || x.v <= o->v)))
				return x.id;
		}
	}
	return -1;
}

static_assert(bad_preset() == -1, "a preset's value out of range, out of order, or its order partner not in it");

/* The preset for an app command, or nullptr */
inline const Preset *preset(uint8_t code)
{
	for (const Preset &p : PRESETS)
		if (p.code == code)
			return &p;
	return nullptr;
}

inline constexpr Bits<9> APP_SHOW_BITS = make_show();
inline constexpr Bits<32> APP_COMMANDS_BITS = make_commands();
inline constexpr const uint8_t (&APP_SHOW)[9] = APP_SHOW_BITS.b;
inline constexpr const uint8_t (&APP_COMMANDS)[32] = APP_COMMANDS_BITS.b;

}

/* Device info (frame 03) without an EEPROM block: the frame's field sizes */
static_assert(sizeof BMS_MODEL - 1 <= 16 && sizeof BMS_MODEL > 1, "BMS_MODEL: 1..16 characters");
static_assert(sizeof BMS_HARDWARE - 1 <= 8, "BMS_HARDWARE: 8 at most");
static_assert(sizeof BMS_SOFTWARE - 1 <= 8, "BMS_SOFTWARE: 8 at most");
static_assert(sizeof BMS_NAME - 1 <= 16, "BMS_NAME: 16 at most");
static_assert(sizeof BMS_PASSCODE - 1 <= 16, "BMS_PASSCODE: 16 at most");
static_assert(sizeof BMS_DATE - 1 <= 8, "BMS_DATE: 8 at most");
static_assert(sizeof BMS_SERIAL - 1 <= 12, "BMS_SERIAL: 12 at most");
static_assert(sizeof BMS_USER_DATA - 1 <= 16, "BMS_USER_DATA: 16 at most");
static_assert(sizeof BMS_SETUP_PASSCODE - 1 <= 16, "BMS_SETUP_PASSCODE: 16 at most");
static_assert(sizeof BMS_USER_DATA2 - 1 <= 16, "BMS_USER_DATA2: 16 at most");

#endif
