#include <FreeRTOS.h>
#include <task.h>

#include <stdlib.h>
#include <string.h>

#include "aux.h"
#include "ble.h"
#include "board.h"
#include "console.h"
#include "eeprom.h"
#include "log.h"
#include "soc.h"

#define EE_SOC     0x3b0
#define EE_CYCLE   0x3b6
#define EE_FULL    0x3c4	// learned full capacity, mAh (as EE_SOC)
#define EE_SELF    0x3ca	// self consumption: 0x5a, u16 mW, u16 mW powersave, sum
/* Defaults until `soc self` saves others: the board's own (board.h) */
#ifdef BOARD_SELF_MW
#define SELF_MW_DEF      BOARD_SELF_MW
#else
#define SELF_MW_DEF      600
#endif
#ifdef BOARD_SELF_MW_SAVE
#define SELF_MW_SAVE_DEF BOARD_SELF_MW_SAVE
#else
#define SELF_MW_SAVE_DEF 200
#endif
/* Learning, as the original (FUN_080135f0): from an empty, the charge
 * that comes in until full, if within this long */
#define LEARN_MS   (24u * 3600 * 1000)
#define EE_MARKER  0x5a
#define FULL_READS 4		// 2 s at the 500 ms check
#define SAVE_STEP_PCT 1
/* As the original: 100 % only once full (the highest cell at the 100 %
 * voltage while charging); counting up stops here until then */
#define UNTIL_FULL_PCT 99

static uint32_t nominal_uah, soc0, soc100;
static uint32_t capacity_uah;		// full: learned, at most nominal
static bool have_settings;
static uint32_t self_mw = SELF_MW_DEF, self_mw_save = SELF_MW_SAVE_DEF;
static int64_t self_uah;		// the board's own use, in all
static int64_t self_ms;			// mW*ms over pack mV, carried
static bool is_full, is_empty;		// states, the original's re-arm
static bool learning;
static int64_t learn_uah;
static TickType_t learn_at;
static const char *learned = "nominal";

static bool started;
static int64_t uah;			// remaining, uAh (signed while adding up)
static int64_t ma_ms;			// below 1 uAh, carried over
static uint32_t saved_uah;
static bool save_due;
static int full_reads, empty_reads;
static TickType_t last;
static uint64_t dsg_uah;		// discharged in all (cycle capacity)
static bool cycle_due;			// EE_CYCLE to write, at the next save
/* From the console (soc total / soc remaining), mAh; NONE: no request.
 * soc_update() takes them, so the counting never races with them */
#define NONE UINT32_MAX
static volatile uint32_t want_total = NONE, want_remaining = NONE;
/* The net current (pack minus own use), averaged over about ETA_TAU_MS */
#define ETA_TAU_MS 60000
static int32_t avg_q8;			// mA * 256: small steps add up
static bool avg_known;
static const char *source = "not started";


static bool read_u32(uint16_t addr, uint32_t &v)
{
	uint8_t b[6];
	if( !eeprom_read(addr, b, sizeof b) || b[0] != EE_MARKER
	    || (uint8_t)(b[1] + b[2] + b[3] + b[4]) != b[5] )
		return false;
	v = b[1] | b[2] << 8 | b[3] << 16 | (uint32_t)b[4] << 24;
	return true;
}


static bool write_u32(uint16_t addr, uint32_t v)
{
	uint8_t b[6] = { EE_MARKER, (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24), 0 };
	b[5] = (uint8_t)(b[1] + b[2] + b[3] + b[4]);
	return eeprom_write(addr, b, sizeof b);
}


static bool capacity_due;		// EE_FULL to write, at the next save

static void set_capacity(uint32_t v, const char *why)
{
	capacity_uah = v;
	learned = why;
	capacity_due = true;
}


void soc_settings(uint32_t capacity_mah, uint32_t soc0_mv, uint32_t soc100_mv)
{
	uint32_t nominal = capacity_mah * 1000;
	soc0 = soc0_mv;
	soc100 = soc100_mv;

	if( have_settings && nominal != nominal_uah ) {
		// As the original (command 0x20): full = nominal, SOC from voltage
		log_printf("soc: nominal capacity %lu mAh: full capacity reset, SOC from voltage",
			(unsigned long)capacity_mah);
		nominal_uah = nominal;
		set_capacity(nominal, "nominal (reset)");
		learning = false;
		started = false;
		return;
	}
	nominal_uah = nominal;

	if( !have_settings ) {
		have_settings = true;
		uint32_t v;
		if( read_u32(EE_CYCLE, v) )
			dsg_uah = (uint64_t)v * 1000;
		uint8_t s[6];
		if( eeprom_read(EE_SELF, s, 6) && s[0] == EE_MARKER
		    && (uint8_t)(s[1] + s[2] + s[3] + s[4]) == s[5] ) {
			self_mw = s[1] | s[2] << 8;
			self_mw_save = s[3] | s[4] << 8;
		}
		// The learned full capacity, else (none, 0, over nominal) nominal
		if( read_u32(EE_FULL, v) && v && (uint64_t)v * 1000 <= nominal ) {
			capacity_uah = v * 1000;
			learned = "learned";
		} else {
			capacity_uah = nominal;
		}
		// The saved value, before the first update can guess from voltage
		if( read_u32(EE_SOC, v) ) {
			if( v <= capacity_uah ) {
				uah = v;
				saved_uah = v;
				started = true;
				source = "saved";
				// Saved at 100 %: it was full (only full gives 100)
				is_full = v == capacity_uah;
				log_printf("soc: %lu of %lu mAh, saved", (unsigned long)(v / 1000),
					(unsigned long)capacity_mah);
			}
		}
	}
	if( capacity_uah > nominal_uah || !capacity_uah )
		capacity_uah = nominal_uah;
	if( started && uah > (int64_t)capacity_uah )
		uah = capacity_uah;
}


void soc_reset(const char *why)
{
	if( !started )
		return;
	log_printf("soc: %s: SOC from voltage again", why);
	learning = false;
	started = false;
}


static void set(uint32_t v, const char *why)
{
	uah = v;
	ma_ms = 0;
	source = why;
	save_due = true;
}


void soc_update(bool valid, uint32_t min_mv, uint32_t max_mv, uint32_t avg_mv, uint32_t pack_mv)
{
	TickType_t now = xTaskGetTickCount();
	if( uint32_t t = want_total; t != NONE ) {
		want_total = NONE;
		dsg_uah = (uint64_t)t * 1000;
		cycle_due = true;
		log_printf("soc: discharged in all set to %lu mAh", (unsigned long)t);
	}
	if( !have_settings || !capacity_uah )
		return;

	if( uint32_t r = want_remaining; r != NONE ) {
		want_remaining = NONE;
		uint64_t v = (uint64_t)r * 1000;
		if( v > capacity_uah )
			v = capacity_uah;
		set((uint32_t)v, "set by console");
		started = true;
		last = now;
		is_full = v == capacity_uah;
		is_empty = false;
		full_reads = empty_reads = 0;
		log_printf("soc: remaining set to %lu of %lu mAh", (unsigned long)(v / 1000),
			(unsigned long)(capacity_uah / 1000));
		return;
	}

	if( !started ) {
		if( !valid )
			return;
		uint32_t pct = avg_mv <= soc0 || soc100 <= soc0 ? 0
			: avg_mv >= soc100 ? 100 : (avg_mv - soc0) * 100 / (soc100 - soc0);
		if (pct > UNTIL_FULL_PCT)
			pct = UNTIL_FULL_PCT;	// full detection gives 100
		set((uint32_t)((uint64_t)capacity_uah * pct / 100), "from voltage");
		started = true;
		last = now;
		log_printf("soc: %lu %% from voltage (average %lu mV)", (unsigned long)pct,
			(unsigned long)avg_mv);
		return;
	}

	// Add up: mA * ms, carried until a whole uAh (3600 mA*ms)
	uint32_t dt = (now - last) * portTICK_PERIOD_MS;
	last = now;
	AuxCurrent c;
	int32_t ma = 0;
	if( dt < 5000 ) {
		int64_t whole = 0;
		bool have = aux_current(c);
		if (have) {
			ma = c.ma;
			ma_ms += (int64_t)ma * dt;
			whole = ma_ms / 3600;
			ma_ms -= whole * 3600;
			if( whole < 0 )
				dsg_uah += (uint64_t)-whole;	// cycles: the pack current only
		}
		// The board's own use: not through the shunt. mW / V = mA
		int32_t own_ma = 0;
		if( pack_mv > 1000 ) {
			uint32_t mw = ble_powered() ? self_mw : self_mw_save;
			own_ma = (int32_t)((uint64_t)mw * 1000 / pack_mv);
			self_ms += (int64_t)mw * 1000 * dt / pack_mv;
			int64_t own = self_ms / 3600;
			self_ms -= own * 3600;
			self_uah += own;
			whole -= own;
		}
		if (have) {
			int32_t net = (ma - own_ma) * 256;
			// Stopped (idle) or turned round: from the new current at
			// once, not a minute's fade of the old one
			bool idle = net < SOC_ETA_MIN_MA * 256 && net > -SOC_ETA_MIN_MA * 256;
			if (!avg_known || idle || (net > 0) != (avg_q8 > 0))
				avg_q8 = net;
			else
				avg_q8 += (int32_t)((int64_t)(net - avg_q8) * dt / (ETA_TAU_MS + dt));
			avg_known = true;
		}
		uah += whole;
		if( learning )
			learn_uah += whole;
		if( learn_uah < 0 )
			learn_uah = 0;
		if( uah < 0 )
			uah = 0;
		if( uah > (int64_t)capacity_uah )
			uah = capacity_uah;
		// Not full yet: no more than 99 %, whatever the count says
		int64_t until_full = (int64_t)capacity_uah * UNTIL_FULL_PCT / 100;
		if (!is_full && uah > until_full)
			uah = until_full;
		if( source[0] != 'c' )
			source = "counting";
	}

	if( valid ) {
		full_reads = max_mv >= soc100 && ma >= 0 ? full_reads + 1 : 0;
		empty_reads = min_mv <= soc0 && ma <= 0 ? empty_reads + 1 : 0;
		// Once per reaching it; again after the original's re-arm: the
		// highest under 90 % of the 100 % voltage or the SOC under 99 %,
		// the lowest over 105 % of the 0 % voltage
		if( is_full && (max_mv < soc100 * 9 / 10 || uah * 100 < (int64_t)capacity_uah * 99) )
			is_full = false;
		if( is_empty && min_mv > soc0 * 105 / 100 )
			is_empty = false;
		if( full_reads >= FULL_READS && !is_full ) {
			is_full = true;
			log_printf("soc: full (cell %lu mV), was %lu mAh", (unsigned long)max_mv,
				(unsigned long)(uah / 1000));
			if( learning ) {
				learning = false;
				uint32_t v = (uint32_t)learn_uah;
				if( !v || v > nominal_uah )
					v = nominal_uah;
				log_printf("soc: learned full capacity %lu mAh (charged since empty %lu mAh)",
					(unsigned long)(v / 1000), (unsigned long)(learn_uah / 1000));
				set_capacity(v, "learned");
			}
			set(capacity_uah, "counting, full");
		}
		if( empty_reads >= FULL_READS && !is_empty ) {
			is_empty = true;
			log_printf("soc: empty (cell %lu mV), was %lu mAh", (unsigned long)min_mv,
				(unsigned long)(uah / 1000));
			set(0, "counting, empty");
		}
	}
	// Learning: from an empty, until full within LEARN_MS
	if( learning && now - learn_at >= pdMS_TO_TICKS(LEARN_MS) ) {
		learning = false;
		log_printf("soc: learning: no full within 24 h, dropped");
	}
	if( is_empty && !learning ) {
		learning = true;
		learn_uah = 0;
		learn_at = now;
		log_printf("soc: learning the full capacity from here");
	}

	uint64_t step = (uint64_t)capacity_uah * SAVE_STEP_PCT / 100;
	int64_t diff = uah - (int64_t)saved_uah;
	if( diff < 0 )
		diff = -diff;
	if( (uint64_t)diff >= step )
		save_due = true;
}


bool soc_save_due()
{
	return (started && save_due) || capacity_due || cycle_due;
}


void soc_save(bool force)
{
	if( capacity_due && write_u32(EE_FULL, capacity_uah / 1000) )
		capacity_due = false;
	if( cycle_due && write_u32(EE_CYCLE, (uint32_t)(dsg_uah / 1000)) )
		cycle_due = false;
	if( !started || (!save_due && !force) )
		return;
	uint32_t v = (uint32_t)uah;
	write_u32(EE_CYCLE, (uint32_t)(dsg_uah / 1000));
	if( write_u32(EE_SOC, v) ) {
		saved_uah = v;
		save_due = false;
	}
}


bool soc_get(uint8_t &pct, uint32_t &remaining_mah, uint32_t &capacity_mah)
{
	if( !started || !capacity_uah )
		return false;
	int64_t v = uah;
	remaining_mah = (uint32_t)(v / 1000);
	capacity_mah = capacity_uah / 1000;
	pct = (uint8_t)(((uint64_t)v * 100 + capacity_uah / 2) / capacity_uah);
	return true;
}


bool soc_eta(uint8_t to_pct, int32_t &ma, uint32_t &minutes)
{
	if (!started || !capacity_uah || !avg_known)
		return false;
	ma = avg_q8 / 256;
	int64_t left;
	if (ma >= SOC_ETA_MIN_MA)
		left = (int64_t)capacity_uah * to_pct / 100 - uah;
	else if (ma <= -SOC_ETA_MIN_MA)
		left = uah;
	else
		return false;
	if (left < 0)
		left = 0;
	// uAh / mA = ms / 3600
	minutes = (uint32_t)(left * 60 / 1000 / (ma > 0 ? ma : -ma));
	return true;
}


void soc_cycles(uint32_t &cycles, uint32_t &cycle_mah)
{
	cycle_mah = (uint32_t)(dsg_uah / 1000);
	// As the original: over the nominal capacity
	cycles = nominal_uah ? (uint32_t)(dsg_uah / nominal_uah) : 0;
}


/* "1927.3" (Ah) -> mAh; at most 3 decimals. false: not a number */
static bool parse_ah(const char *s, uint32_t &mah)
{
	uint64_t v = 0;
	int dec = -1;
	if( !*s )
		return false;
	for( ; *s; ++s ) {
		if( *s == '.' && dec < 0 ) {
			dec = 0;
			continue;
		}
		if( *s < '0' || *s > '9' || dec == 3 )
			return false;
		v = v * 10 + (uint64_t)(*s - '0');
		if( dec >= 0 )
			++dec;
		if( v > 4000000000ull )
			return false;
	}
	for( int d = dec < 0 ? 0 : dec; d < 3; ++d )
		v *= 10;
	if( v > 4000000000ull )
		return false;
	mah = (uint32_t)v;
	return true;
}


void soc_command(int argc, char **argv)
{
	if( argc == 3 && !strcmp(argv[1], "total") ) {
		uint32_t mah;
		if( !parse_ah(argv[2], mah) ) {
			console_printf("soc total <Ah>   (all the charge discharged, e.g. 1927.3)\r\n");
			return;
		}
		want_total = mah;
		console_printf("soc: discharged in all = %lu mAh, saved with the next reading\r\n", (unsigned long)mah);
		if( nominal_uah )
			console_printf("     %lu cycles of %lu mAh\r\n", (unsigned long)((uint64_t)mah * 1000 / nominal_uah),
				(unsigned long)(nominal_uah / 1000));
		return;
	}
	if( argc == 3 && !strcmp(argv[1], "remaining") ) {
		char *a = argv[2];
		size_t n = strlen(a);
		bool pct = n && a[n - 1] == '%';
		if( pct )
			a[n - 1] = 0;
		uint32_t mah;
		if( !parse_ah(a, mah) || (pct && mah > 100000) ) {
			console_printf("soc remaining <Ah> | <percent>%%   (e.g. 310.8 or 99%%)\r\n");
			return;
		}
		if( !have_settings || !capacity_uah ) {
			console_printf("soc: no capacity yet\r\n");
			return;
		}
		if( pct )
			mah = (uint32_t)((uint64_t)capacity_uah / 1000 * mah / 100000);
		if( mah > capacity_uah / 1000 )
			mah = capacity_uah / 1000;
		want_remaining = mah;
		console_printf("soc: remaining = %lu of %lu mAh, saved with the next reading\r\n", (unsigned long)mah,
			(unsigned long)(capacity_uah / 1000));
		return;
	}
	if( argc == 4 && !strcmp(argv[1], "self") ) {
		int a = atoi(argv[2]), b = atoi(argv[3]);
		if( a < 0 || a > 10000 || b < 0 || b > 10000 ) {
			console_printf("soc self <mW> <mW powersave>   (0..10000)\r\n");
			return;
		}
		uint8_t s[6] = { EE_MARKER, (uint8_t)a, (uint8_t)(a >> 8), (uint8_t)b, (uint8_t)(b >> 8), 0 };
		s[5] = (uint8_t)(s[1] + s[2] + s[3] + s[4]);
		if( !eeprom_write(EE_SELF, s, 6) ) {
			console_printf("soc: EEPROM write failed\r\n");
			return;
		}
		self_mw = a;
		self_mw_save = b;
		log_printf("soc: own consumption %d mW, powersave %d mW", a, b);
		return;
	}
	if( argc == 3 && !strcmp(argv[1], "capacity") && !strcmp(argv[2], "reset") ) {
		set_capacity(nominal_uah, "nominal (reset)");
		learning = false;
		if( uah > (int64_t)capacity_uah )
			uah = capacity_uah;
		console_printf("soc: full capacity = nominal\r\n");
		return;
	}
	if( argc != 1 ) {
		console_printf("soc | soc self <mW> <mW powersave> | soc capacity reset\r\n"
			"    | soc total <Ah> | soc remaining <Ah>|<percent>%%\r\n");
		return;
	}
	uint8_t pct;
	uint32_t rem, cap;
	if( soc_get(pct, rem, cap) )
		console_printf("SOC %u %%, %lu of %lu mAh (%s)\r\n", pct, (unsigned long)rem, (unsigned long)cap, source);
	else
		console_printf("SOC -- (%s)\r\n", source);
	console_printf("full capacity %lu mAh (%s), nominal %lu mAh\r\n", (unsigned long)(capacity_uah / 1000), learned,
		(unsigned long)(nominal_uah / 1000));
	console_printf("discharged in all %lu mAh: %lu cycles\r\n", (unsigned long)(dsg_uah / 1000),
		(unsigned long)(nominal_uah ? dsg_uah / nominal_uah : 0));
	if( learning )
		console_printf("learning: %lu mAh charged since empty, %lu min ago\r\n", (unsigned long)(learn_uah / 1000),
			(unsigned long)((xTaskGetTickCount() - learn_at) / configTICK_RATE_HZ / 60));
	else
		console_printf("learning: waits for an empty (lowest cell at the SOC 0 %% voltage)\r\n");
	console_printf("own consumption %lu mW, powersave %lu mW (now %s): %lu mAh since start\r\n",
		(unsigned long)self_mw, (unsigned long)self_mw_save, ble_powered() ? "full" : "powersave",
		(unsigned long)(self_uah / 1000));
}


const char *soc_source()
{
	return source;
}
