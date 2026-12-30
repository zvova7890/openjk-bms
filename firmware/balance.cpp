#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include <FreeRTOS.h>
#include <task.h>

#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/timer.h>

#include "adc.h"
#include "aux.h"
#include "settings.h"
#include "balance.h"
#include "board.h"
#include "watchdog.h"
#include "balance_pick.h"
#include "cells.h"
#include "console.h"
#include "eeprom.h"
#include "log.h"
#include "protect.h"
#include "shiftreg.h"


#define ADC_CH_CURRENT 6	/* PA6 */

/* 72 MHz timer clocks. The original (15.41 and V21.02, their timers read
 * in QEMU while balancing): TIM3 (draw) 300 kHz, period 240; TIM1 (push)
 * 120 kHz, period 600, both PSC 0. A board can set its own
 * (board.h, measured). `bal freq` changes them until the next boot (RAM
 * only), for measuring */
#ifndef BOARD_BAL_DRAW_KHZ
#define BOARD_BAL_DRAW_KHZ 300
#endif
#ifndef BOARD_BAL_PUSH_KHZ
#define BOARD_BAL_PUSH_KHZ 120
#endif
#define TIMER_HZ    72000000u
#define DRAW_PERIOD (TIMER_HZ / 1000 / BOARD_BAL_DRAW_KHZ)
#define PUSH_PERIOD (TIMER_HZ / 1000 / BOARD_BAL_PUSH_KHZ)
#define DRAW_KHZ_MIN 50
#define DRAW_KHZ_MAX 600
#define PUSH_KHZ_MIN 10
#define PUSH_KHZ_MAX 600
static uint32_t draw_period = DRAW_PERIOD, push_period = PUSH_PERIOD;
static volatile bool freq_changed;	// the next slice ramps from the bottom

#define CELL_MIN_MV 2500
#define CELL_MAX_MV 4300

struct Phase
{
	const char *name;
	uint32_t timer;
	enum tim_oc_id oc;
	uint32_t *period;
	uint32_t max_pct;
};

static const Phase DRAW = { "draw", TIM3, TIM_OC2, &draw_period, 95 };
static const Phase PUSH = { "push", TIM1, TIM_OC1, &push_period, 80 };


static void pwm_setup(uint32_t timer, enum tim_oc_id oc, uint32_t period)
{
	timer_set_mode(timer, TIM_CR1_CKD_CK_INT, TIM_CR1_CMS_EDGE, TIM_CR1_DIR_UP);
	timer_set_prescaler(timer, 0);
	timer_set_period(timer, period - 1);
	timer_enable_preload(timer);
	timer_set_oc_mode(timer, oc, TIM_OCM_PWM1);
	timer_enable_oc_preload(timer, oc);
	timer_set_oc_polarity_high(timer, oc);
	timer_set_oc_value(timer, oc, 0);
	timer_enable_oc_output(timer, oc);
	timer_generate_event(timer, TIM_EGR_UG);
	timer_enable_counter(timer);
}


static void balance_task(void *);
static TaskHandle_t task;


void balance_init()
{
	rcc_periph_clock_enable(RCC_GPIOA);
	rcc_periph_clock_enable(RCC_AFIO);
	rcc_periph_clock_enable(RCC_TIM1);
	rcc_periph_clock_enable(RCC_TIM3);

	pwm_setup(TIM3, TIM_OC2, DRAW_PERIOD);
	pwm_setup(TIM1, TIM_OC1, PUSH_PERIOD);
	// Advanced timer: outputs need MOE. Only CH1, not CH1N (PB13 = 595 latch)
	timer_enable_break_main_output(TIM1);

	// Duty 0 = low, as the pins idle with the original
	gpio_set_mode(GPIOA, GPIO_MODE_OUTPUT_50_MHZ, GPIO_CNF_OUTPUT_ALTFN_PUSHPULL, GPIO7 | GPIO8);

	xTaskCreate(balance_task, "bal", 320, nullptr, 1, &task);
}


static void set_duty(const Phase &p, uint32_t pct)
{
	timer_set_oc_value(p.timer, p.oc, *p.period * pct / 100);
}


static void pwm_off()
{
	set_duty(DRAW, 0);
	set_duty(PUSH, 0);
}


static void freq_status()
{
	console_printf("         PWM draw %lu kHz, push %lu kHz%s\r\n", (unsigned long)(TIMER_HZ / draw_period / 1000),
		(unsigned long)(TIMER_HZ / push_period / 1000),
		draw_period == DRAW_PERIOD && push_period == PUSH_PERIOD ? " (board default; the original: 300 / 120)"
			: " (bal freq, until reboot)");
}


/* Under hw_lock() (console): no burst runs. Output off, the new period
 * loaded at once */
static void set_freq(const Phase &p, uint32_t khz)
{
	uint32_t period = (TIMER_HZ / 1000 + khz / 2) / khz;
	*p.period = period;
	timer_set_oc_value(p.timer, p.oc, 0);
	timer_set_period(p.timer, period - 1);
	timer_generate_event(p.timer, TIM_EGR_UG);
	freq_changed = true;
	log_printf("bal: %s PWM %lu Hz (period %lu)", p.name, (unsigned long)(TIMER_HZ / period), (unsigned long)period);
}


/* The board's PA6 scale and the PA6 -> cell mA fit (board.h), else the
 * 40 A board's: 3.0 V (15.41), mA = 0.416 * mV - 81 (clamp meter) */
#ifndef BOARD_ADC_MV
#define BOARD_ADC_MV 3000
#endif
#ifndef BOARD_BAL_MA_PER_V
#define BOARD_BAL_MA_PER_V   416	// cell mA per PA6 V
#define BOARD_BAL_MA_OFFSET  81
#endif
/* The original's own balance "mA" from PA6 mV, which its wire resistance
 * is in: mV * 1000 / this (15.41: 1 mV = 1 "mA") */
#ifndef BOARD_BAL_JK_DIV
#define BOARD_BAL_JK_DIV 1000
#endif

static int jk_ma(int pa6_mv)
{
	return pa6_mv * 1000 / BOARD_BAL_JK_DIV;
}

/* PA6 in mV, scaled as the original (its reference, BOARD_ADC_MV) */
static int current_reading()
{
	return (int)(cells_adc_filtered(ADC_CH_CURRENT) * BOARD_ADC_MV / 4096);
}


/* The original (FUN_0800c56e, FUN_0800c738) compares the PA6 change in mV
 * with setting 18 as is, 1 mV = 1 "mA": not the cell current on this board
 * (balance_real_ma). Internally the limits stay PA6 mV ("mA" below);
 * setting 18 is real cell mA here, turned into PA6 mV by max_ma(). Draw
 * reads negative, push positive */
static int to_ma(int mv_delta)
{
	return mv_delta;
}

/* Hardware interlock: a 393 comparator (channel B, IN- = capacitor, IN+ =
 * ~920 mV reference) clamps the push driver's input (TPM27524 INB) through
 * a SOT-23 while the capacitor is under ~0.92 V. A push then reads no
 * current and ends as "capacitor empty". As the original, nothing in
 * software limits the capacitor: a draw runs until it is "full" */

/* Over this, whatever the limit: stop */
/* PA6 mV. SETTING_MAX_MA caps setting 18 (~585 mA real); the hard limit
 * stays 200 over it: the ramp overshoots by over 100 */
#define PA6_FULL_MV (4095 * BOARD_ADC_MV / 4096)
#define CLIP_MARGIN_MV 50
#define SETTING_MAX_MA 1600
#define HARD_LIMIT_MA  1800

/* Settings (models/<model>/model.h) used by the original's balance check
 * (FUN_0800c476), index * 4 = BD6A cfg offset: cell OVP (lowest cell
 * under it), balance trigger (highest - lowest at least it), max balance
 * current (real mA here), cell count, balancer switch, start balance
 * voltage (highest cell at least it) */

/* A setting as last read (setting::keep()), logged when the EEPROM didn't
 * answer. The balancer switch's default is off: off until read */
static uint32_t kept_setting(setting::Id id, setting::Kept &s)
{
	if (!setting::keep(id, s))
		log_printf("bal: setting %d unreadable, %s %lu", (int)id, s.known ? "kept" : "default",
			(unsigned long)s.v);
	return s.v;
}


/* PA6 mV for a real cell current, the inverse of balance_real_ma */
static int pa6_for_real_ma(int ma)
{
	return (ma + BOARD_BAL_MA_OFFSET) * 1000 / BOARD_BAL_MA_PER_V;
}

/* Read each time: setting 18 (real cell mA) applies at the next start or
 * burst. Called under hw_lock() (console commands), as the EEPROM needs.
 * Returns the PA6 mV limit, at most SETTING_MAX_MA (~585 mA real) */
static int max_ma()
{
	static setting::Kept kept;
	uint32_t ma = kept_setting(setting::BAL_MA, kept);
	int mv = pa6_for_real_ma(ma > 5000 ? 5000 : (int)ma);
	return mv > SETTING_MAX_MA ? SETTING_MAX_MA : mv;
}


struct Trace
{
	uint16_t ms;
	uint8_t pct;
	int16_t current;
};


/* Experiment: more 595 bits during bursts (bal extra <hex>) */
static uint32_t extra_bits;


enum Stop
{
	STOP_TIME,	// ran out of time
	STOP_DONE,	// capacitor full (draw) or empty (push)
	STOP_FAULT	// refused, over a limit, reverse current
};

struct Result
{
	Stop stop;
	long mas;	// PA6 mV*s (draw negative, push positive)
	long real_mas;	// the same in real cell mA*s, each step converted
	const char *why;
};

/* Duty controller, kept across bursts as the original does (its duty and
 * saturation count survive the 1 s slices: a ramp to full duty plus 11
 * saturated steps doesn't fit one slice) */
struct Control
{
	uint32_t pct = 5, step = 1, saturated = 0;
};


/* One burst on cell n (0 based), as FUN_0800c56e / FUN_0800c738.
 * verbose: print the trace */
static Result burst(const Phase &p, int n, uint32_t ms, int limit, bool hold, bool verbose,
	Control &c)
{
	// Only when verbose, from the console: the balancer's own bursts run
	// in another task
	static_assert(sizeof(Trace) * 50 <= CONSOLE_SCRATCH);
	Trace *trace = (Trace *)console_scratch;
	int traced = 0;

	cells_round_drop();
	uint32_t before = cell_read_mv(n);
	if( before < CELL_MIN_MV || before > CELL_MAX_MV ) {
		if( verbose )
			console_printf("bal: cell %d reads %lu mV, not %u..%u: refused\r\n",
				n + 1, (unsigned long)before, CELL_MIN_MV, CELL_MAX_MV);
		return { STOP_FAULT, 0, 0, "cell out of range" };
	}

	int base = current_reading();
	// PA6 only reads 0..~3000 mV around its idle level (~2020): a push
	// (positive) clips at ~980 over it, a draw at ~2020 under. Over that
	// the reading is stuck and can't regulate: cap the limit under the
	// clip, and a clipped reading counts as over the limit
	int room = &p == &PUSH ? PA6_FULL_MV - base : base;
	if( limit > room - CLIP_MARGIN_MV )
		limit = room - CLIP_MARGIN_MV;
	if( limit < 50 ) {
		return { STOP_FAULT, 0, 0, "PA6 out of range" };
	}
	cell_select(n, extra_bits);
	shiftreg_write(cell_bits(n) | SR_BALANCE | extra_bits);

	// The original starts at 20 % and steps 5 %: overshoots here.
	// Start at 5 %, 1 % steps
	int peak = 0;
	long sum = 0, real_sum = 0;
	int steps = 0;
	const char *why = "time";
	Stop stop = STOP_TIME;
	TickType_t start = xTaskGetTickCount();
	TickType_t last = start;

	for( ;; ) {
		uint32_t elapsed = (xTaskGetTickCount() - start) * portTICK_PERIOD_MS;
		if( elapsed >= ms )
			break;

		set_duty(p, c.pct);
		vTaskDelayUntil(&last, pdMS_TO_TICKS(10));
		// A console burst holds hw_lock() up to a minute: protection waits
		watchdog_feed();
		int i = to_ma(current_reading() - base);
		int mag = abs(i);
		sum += i;
		real_sum += balance_real_ma(i);
		++steps;
		if( abs(i) > abs(peak) )
			peak = i;

		if( verbose && traced < 50 && steps % ((ms / 10 + 49) / 50) == 0 )
			trace[traced++] = { (uint16_t)elapsed, (uint8_t)c.pct, (int16_t)i };

		// V15: only the push stops on a reverse current
		if( &p == &PUSH && i < -500 ) {
			why = "reverse current";
			stop = STOP_FAULT;
			break;
		}
		if( mag > HARD_LIMIT_MA ) {
			why = "over the hard limit";
			stop = STOP_FAULT;
			break;
		}
		int now = base + i;
		bool clipped = now >= PA6_FULL_MV - 10 || now <= 10;
		if( mag > limit || clipped ) {
			c.step = 1;
			c.pct = c.pct < 6 ? 5 : c.pct - 1;
		} else {
			c.pct = c.pct + c.step > p.max_pct ? p.max_pct : c.pct + c.step;
		}

		c.saturated = c.pct == p.max_pct && mag < limit / 2 ? c.saturated + 1 : 0;
		if( c.saturated > 10 && !hold ) {
			why = &p == &DRAW ? "capacitor full" : "capacitor empty";
			stop = STOP_DONE;
			break;
		}
	}

	// As the original: PWM off, 3 ms, converter off, 2 ms
	pwm_off();
	vTaskDelay(pdMS_TO_TICKS(3));
	shiftreg_write(cell_bits(n));
	vTaskDelay(pdMS_TO_TICKS(2));
	cell_deselect(n);

	long mas = sum / 100;	// 10 ms steps
	if( stop != STOP_TIME )
		c = Control();	// as the original: fresh ramp after full/empty/fault

	if( verbose ) {
		uint32_t after = cell_read_mv(n);
		console_printf("%s cell %d: %d steps, stop: %s\r\n", p.name, n + 1, steps, why);
		console_printf("  ms     duty  PA6 mV (base %d mV)\r\n", base);
		for( int k = 0; k < traced; ++k )
			console_printf("  %5u  %3u%%  %5d\r\n", trace[k].ms, trace[k].pct, trace[k].current);
		long mean = steps ? sum / steps : 0;
		console_printf("  mean %d mA (PA6 %ld mV), peak PA6 %d mV; cell %lu -> %lu mV\r\n",
			balance_real_ma((int)mean), mean, peak, (unsigned long)before, (unsigned long)after);
		log_printf("bal: %s cell %d, mean %d mA (PA6 %ld mV), %s", p.name, n + 1,
			balance_real_ma((int)mean), mean, why);
	}
	return { stop, mas, real_sum / 100, why };
}


/* Wire resistance scan results (the scan itself: wire_scan) */
#define WIRE_EMPTY_S 90		// at most, emptying the capacitor first
#define WIRE_READS 5

struct Wire
{
	bool done = false;		// a scan finished
	uint16_t mohm[BOARD_CELLS] = {};
	uint16_t drop[BOARD_CELLS] = {};	// mean drop under the scan current, mV
	int limit = 0;			// the scan current, PA6 mV
	uint32_t abnormal = 0;		// bit n: not measured, or wire_judge
	const char *why[BOARD_CELLS] = {};	// per cell: null = measured
	const char *state = "not run";
	TickType_t at = 0;
};
static Wire wire;
static volatile bool wire_request = true;	// at power-up, as the original
/* wire_judge's verdict, the app's wire status and alarm; read by the BLE
 * task */
static volatile uint32_t wire_bad;
/* Balancing blocked by a bad wire: scan again this long after the last
 * scan (the original waits for a reset or a cell count change) */
#define WIRE_RETRY_MS (30 * 60 * 1000)


/*
 * Abnormal wires, as the original's FUN_0800c476 (run each time it
 * decides to balance), in drop terms: its threshold R > min((avg - 1200)
 * * 1000 / I, 4000) / 4, R = drop * 1000 / I / 4, is drop > min(avg cell
 * - 1200 mV, 4 * I), and R < 5 is drop < I / 50, I = the limit in the
 * original's mA (jk_ma).
 * So: the cell would sag under 1.2 V through its wire, or the drop is
 * implausibly large or small. A cell the scan couldn't measure counts too
 */
static uint32_t wire_judge(const Wire &w, uint32_t avg_mv, int cells)
{
	if( !w.done )
		return 0;
	int lim = jk_ma(w.limit);
	int hi = 4 * lim;
	if( avg_mv > 1200 && (int)avg_mv - 1200 < hi )
		hi = (int)avg_mv - 1200;
	uint32_t bad = 0;
	for( int n = 0; n < cells && n < BOARD_CELLS; ++n )
		if( w.why[n] || w.drop[n] * 50 < lim || w.drop[n] > hi )
			bad |= 1u << n;
	return bad;
}


/* Balancing in its own task: one direction at a time, in 1 s slices,
 * switched only by "full" (draw) and "empty" (push), as the original.
 * Which cells: balance_pick.h, from every cell's average over its last
 * readings (one round each slice); the original picked plain max / min of
 * one round every 5 s (FUN_0800bde8), on noise at a few mV.
 * Balancing while (FUN_0800c476) the switch is on, highest >= the start
 * voltage, lowest < OVP, and the averages' spread: starting at the
 * trigger, until under balpick::stop_mv(). Near the end the readings
 * under load decide nothing: when the spread looks done, a check rests
 * (no burst) REST_MS, takes SAMPLES rested rounds and decides on those;
 * one that goes on keeps the next check CHECK_GAP_MS away.
 * Otherwise idle, and the next balancing starts with a draw.
 * Each slice holds hw_lock(): console commands wait for its end */
#define SLICE_MS     1000
#define SETTINGS_MS  5000
#define REST_MS      4000
#define CHECK_MS     500	// a check's slice
#define CHECK_GAP_MS 60000

struct Conditions
{
	uint32_t on, trigger, start, ovp, uvp, cells;
};

/* From the EEPROM settings; cells_override > 0 replaces the cell count.
 * Under hw_lock() */
static Conditions read_conditions(uint32_t cells_override)
{
	static setting::Kept on, trigger, start, ovp, uvp, cells;
	Conditions k;
	k.on = kept_setting(setting::BAL_ON, on);
	k.trigger = kept_setting(setting::BAL_TRIGGER, trigger);
	k.start = kept_setting(setting::BAL_START_MV, start);
	k.ovp = kept_setting(setting::CELL_OVP, ovp);
	k.uvp = kept_setting(setting::CELL_UVP, uvp);
	k.cells = kept_setting(setting::CELL_COUNT, cells);
	if (cells_override)
		k.cells = cells_override;
	return k;
}

/* Not in the original: when balancing may run (balance.h). Set under hw_lock() (the task
 * reads it under it); the pack state from each step */
#define EE_BAL_MODE 0x3e0

/* Adaptive draw piece (balance_pick.h): settings (bal piece, EEPROM), and
 * the size learned since boot, kept across runs */
#define EE_BAL_PIECE 0x3e8
static balpick::PieceCfg piece_cfg = balpick::PIECE_DEFAULT;
static uint32_t piece_now;		// 0: piece_cfg.start
static balpick::PieceWhy piece_why = balpick::PIECE_START;
static int piece_closed;
static BalanceMode mode = { BAL_WHEN_ALL, BAL_IDLE_MA_DEFAULT, BAL_SETTLE_S_DEFAULT };
static uint8_t pack = PACK_UNKNOWN;
static bool idle_seen;
static TickType_t idle_since;


bool balance_mode_valid(const BalanceMode &m)
{
	return m.when >= 1 && m.when <= BAL_WHEN_ALL && m.idle_ma >= BAL_IDLE_MA_MIN
		&& m.idle_ma <= BAL_IDLE_MA_MAX && m.settle_s <= BAL_SETTLE_S_MAX;
}


static void mode_record(const BalanceMode &m, uint8_t r[7])
{
	r[0] = 0x5a;
	r[1] = m.when;
	r[2] = (uint8_t)m.idle_ma;
	r[3] = (uint8_t)(m.idle_ma >> 8);
	r[4] = (uint8_t)m.settle_s;
	r[5] = (uint8_t)(m.settle_s >> 8);
	r[6] = (uint8_t)(r[1] + r[2] + r[3] + r[4] + r[5]);
}


/* At start, under hw_lock(). None or a bad one: the defaults (as the
 * original: no current check) */
static void load_mode()
{
	uint8_t r[7];
	if (!eeprom_read(EE_BAL_MODE, r, sizeof r)) {
		log_printf("bal: mode unreadable, balancing whatever the current");
		return;
	}
	if (r[0] != 0x5a)
		return;
	BalanceMode m = { r[1], (uint16_t)(r[2] | r[3] << 8), (uint16_t)(r[4] | r[5] << 8) };
	uint8_t check[7];
	mode_record(m, check);
	if (check[6] != r[6] || !balance_mode_valid(m)) {
		log_printf("bal: mode record invalid, balancing whatever the current");
		return;
	}
	mode = m;
}


static void when_text(uint8_t when, char *s, size_t n)
{
	if (when == BAL_WHEN_ALL) {
		snprintf(s, n, "always");
		return;
	}
	snprintf(s, n, "%s%s%s%s%s", when & BAL_WHEN_CHARGE ? "charging" : "",
		when & BAL_WHEN_CHARGE && when & (BAL_WHEN_IDLE | BAL_WHEN_DISCHARGE) ? ", " : "",
		when & BAL_WHEN_IDLE ? "idle" : "",
		when & BAL_WHEN_IDLE && when & BAL_WHEN_DISCHARGE ? ", " : "",
		when & BAL_WHEN_DISCHARGE ? "discharging" : "");
}


static void print_as(char *s, size_t n, uint32_t mas)
{
	snprintf(s, n, "%lu.%lu As", (unsigned long)(mas / 1000), (unsigned long)(mas % 1000 / 100));
}


/* The piece settings' EEPROM record at EE_BAL_PIECE: 0x5a, u16 start,
 * u16 min (0.1 As), u8 grow %, u16 max (0.1 As, 0: full), sum of the 7 */
static void piece_record(const balpick::PieceCfg &c, uint8_t r[9])
{
	uint16_t st = (uint16_t)(c.start / 100), mn = (uint16_t)(c.min / 100), mx = (uint16_t)(c.max / 100);
	r[0] = 0x5a;
	r[1] = (uint8_t)st;
	r[2] = (uint8_t)(st >> 8);
	r[3] = (uint8_t)mn;
	r[4] = (uint8_t)(mn >> 8);
	r[5] = (uint8_t)c.grow_pct;
	r[6] = (uint8_t)mx;
	r[7] = (uint8_t)(mx >> 8);
	uint8_t sum = 0;
	for (int i = 1; i < 8; ++i)
		sum = (uint8_t)(sum + r[i]);
	r[8] = sum;
}


static bool piece_cfg_valid(const balpick::PieceCfg &c)
{
	const uint32_t most = 0xffffu * 100;	// the record's u16 of 0.1 As
	return c.min >= 100 && c.min <= c.start && c.start <= most && c.grow_pct >= 1 && c.grow_pct <= 100
		&& (c.max == 0 || (c.max >= c.start && c.max <= most));
}


static void load_piece()
{
	uint8_t r[9];
	if (!eeprom_read(EE_BAL_PIECE, r, sizeof r) || r[0] != 0x5a)
		return;		// unreadable or absent: the defaults
	balpick::PieceCfg c = { (uint32_t)(r[1] | r[2] << 8) * 100, (uint32_t)(r[3] | r[4] << 8) * 100,
		(uint32_t)(r[6] | r[7] << 8) * 100, r[5] };
	uint8_t check[9];
	piece_record(c, check);
	if (check[8] != r[8] || !piece_cfg_valid(c)) {
		log_printf("bal: piece record invalid, the defaults");
		return;
	}
	piece_cfg = c;
}


static bool save_piece(const balpick::PieceCfg &c)
{
	uint8_t r[9];
	piece_record(c, r);
	if (!eeprom_write(EE_BAL_PIECE, r, sizeof r)) {
		log_printf("bal: piece settings not saved, EEPROM write failed");
		return false;
	}
	taskENTER_CRITICAL();
	piece_cfg = c;
	// A new start or limits: the size from them, learning again
	piece_now = balpick::clamp_piece(c.start, c);
	piece_why = balpick::PIECE_START;
	taskEXIT_CRITICAL();
	return true;
}


/* "4", "4.5": As to mAs, tenths at most */
static bool parse_as(const char *s, uint32_t &mas)
{
	uint32_t whole = 0, tenth = 0;
	const char *p = s;
	if (!*p)
		return false;
	while (*p >= '0' && *p <= '9' && whole < 100000)
		whole = whole * 10 + (uint32_t)(*p++ - '0');
	if (*p == '.') {
		++p;
		if (*p < '0' || *p > '9')
			return false;
		tenth = (uint32_t)(*p++ - '0');
	}
	if (*p || p == s)
		return false;
	mas = whole * 1000 + tenth * 100;
	return true;
}


static void piece_status()
{
	char now[16], st[16], mn[16], mx[16];
	uint32_t cur = piece_now ? piece_now : balpick::clamp_piece(piece_cfg.start, piece_cfg);
	print_as(now, sizeof now, cur);
	print_as(st, sizeof st, piece_cfg.start);
	print_as(mn, sizeof mn, piece_cfg.min);
	if (piece_cfg.max)
		print_as(mx, sizeof mx, piece_cfg.max);
	else
		snprintf(mx, sizeof mx, "full");
	static const char *const why[] = { "start", "kept", "doubled", "halved", "cut to a full fill",
		"kept: the last cycle's cells started under the noise apart" };
	console_printf("         piece %s (%s", now, why[piece_why]);
	if (piece_why == balpick::PIECE_SMALL_GAP)
		console_printf(", %lu mV", (unsigned long)balpick::PIECE_MIN_GAP_MV);
	if (piece_why != balpick::PIECE_START && piece_why != balpick::PIECE_SMALL_GAP)
		console_printf(": gap closed %d %%", piece_closed);
	console_printf("); start %s, min %s, double under %lu %%, max %s\r\n", st, mn,
		(unsigned long)piece_cfg.grow_pct, mx);
}


bool balance_set_mode(const BalanceMode &m)
{
	if (!balance_mode_valid(m))
		return false;
	uint8_t r[7];
	mode_record(m, r);
	if (!eeprom_write(EE_BAL_MODE, r, sizeof r)) {
		log_printf("bal: mode not saved, EEPROM write failed");
		return false;
	}
	taskENTER_CRITICAL();
	mode = m;
	taskEXIT_CRITICAL();
	char w[40];
	when_text(m.when, w, sizeof w);
	log_printf("bal: mode %s, idle under %u mA for %u s", w, m.idle_ma, m.settle_s);
	return true;
}


void balance_mode(BalanceMode &m, uint8_t &p)
{
	taskENTER_CRITICAL();
	m = mode;
	p = pack;
	taskEXIT_CRITICAL();
}


static const char *const PACK_NAMES[] = { "no current reading", "charging", "idle", "discharging", "settling" };

/* Each step: the pack state from the current */
static void update_pack()
{
	AuxCurrent c;
	uint8_t p;
	if (!aux_current(c)) {
		p = PACK_UNKNOWN;
		idle_seen = false;
	} else if (c.ma > (int32_t)mode.idle_ma) {
		p = PACK_CHARGING;
		idle_seen = false;
	} else if (c.ma < -(int32_t)mode.idle_ma) {
		p = PACK_DISCHARGING;
		idle_seen = false;
	} else {
		TickType_t now = xTaskGetTickCount();
		if (!idle_seen) {
			idle_seen = true;
			idle_since = now;
		}
		uint32_t ms = (now - idle_since) * portTICK_PERIOD_MS;
		p = ms >= mode.settle_s * 1000u ? PACK_IDLE : PACK_SETTLING;
	}
	pack = p;
}


/* Why the mode blocks balancing now, or null */
static const char *mode_blocked()
{
	if (mode.when == BAL_WHEN_ALL)
		return nullptr;
	switch (pack) {
	case PACK_CHARGING:
		return mode.when & BAL_WHEN_CHARGE ? nullptr : "mode: not while charging";
	case PACK_DISCHARGING:
		return mode.when & BAL_WHEN_DISCHARGE ? nullptr : "mode: not while discharging";
	case PACK_IDLE:
		return mode.when & BAL_WHEN_IDLE ? nullptr : "mode: not while idle";
	case PACK_SETTLING:
		return "mode: settling";
	default:
		return "mode: no current reading";
	}
}


/* Written by the task under hw_lock(), read by the console under it */
struct Balancer
{
	bool running = false;
	volatile bool stop = false;
	uint32_t ms = 0;		// 0: until stopped
	int limit = 0;
	Conditions k = {};
	uint32_t cells_override = 0;	// from "bal start", 0: EEPROM
	TickType_t started = 0;
	uint32_t ended_ms = 0;		// run length once over
	const Phase *dir = &DRAW;
	Control c = {};
	const char *state = nullptr;	// direction, or why idle; null: never ran
	const char *why = "";		// why the last run ended
	int hi = 0, lo = 0;
	int last_ma = 0;		// mean of the last slice
	uint32_t mv[BOARD_CELLS] = {};
	uint32_t first[BOARD_CELLS] = {};
	long drawn = 0, pushed = 0;
	long piece_drawn = 0;		// mAs drawn since the capacitor was empty
	bool by_piece = false;		// this draw ended on the piece, not full
	bool cycle_full = false;	// this cycle's draw stopped at full
	int cycle_src = -1, cycle_dst = -1;	// cells drawn from / pushed into
	uint32_t start_x8[BOARD_CELLS] = {};	// averages when the draw began
	int fills = 0, empties = 0, pieces = 0;
	int faults = 0;			// in a row; a good slice clears it
	int faults_total = 0;
	uint32_t idle_ms = 0;
	uint32_t next_settings = 0;
	bool active = false;		// between start (trigger) and stop
	bool checking = false;		// resting for the stop decision
	uint32_t check_rest_until = 0;	// run ms
	uint32_t next_check = 0;	// run ms
	uint32_t delay_ms = SLICE_MS;	// the next idle wait
	bool force = false;		// `forced` as the last step saw it
	bool only_force = false;	// the force started this run: over with it
};

static Balancer b;

/* Forced balancing (balance.h): written under hw_lock() */
static volatile bool forced;
static volatile uint8_t force_wait = FORCE_WAIT_NONE;
static volatile uint8_t force_ended = FORCE_END_NONE;

/* Its cell readings and picks (balance_pick.h): reset with it, kept out
 * of it so a fresh Balancer stays small on the stack */
static balpick::State pick;



static uint32_t run_ms()
{
	return (xTaskGetTickCount() - b.started) * portTICK_PERIOD_MS;
}


/* One round of readings: the latest (status) and into the averages */
static void sample()
{
	// The protection's round, just read between the slices, else its own
	if (!cells_round_take(b.mv, (int)b.k.cells)) {
		for (int n = 0; n < (int)b.k.cells; ++n)
			b.mv[n] = cell_read_mv(n);
	}
	if( pick.cells != (int)b.k.cells )
		balpick::reset(pick, (int)b.k.cells);
	balpick::sample(pick, b.mv);
	balpick::update(pick);
	b.hi = pick.hi < 0 ? 0 : pick.hi;
	b.lo = pick.lo < 0 ? 0 : pick.lo;
}


enum Step
{
	STEP_OVER,	// the run is over
	STEP_SLICE,	// a slice ran
	STEP_IDLE	// conditions not met: wait a slice
};

#define MAX_FAULTS 10


/* The force is over; the balancer goes on by the settings */
static void force_end(uint8_t how)
{
	static const char *const what[] = { "", "balanced", "stopped", "too many faults" };
	forced = false;
	force_wait = FORCE_WAIT_NONE;
	force_ended = how;
	log_printf("bal: force over: %s", what[how]);
}


/* The step after it: nothing kept from the forced run. Over when only the
 * force ran it */
static Step after_force()
{
	b.force = false;
	b.active = false;
	b.checking = false;
	b.faults = 0;
	b.dir = &DRAW;
	b.c = Control();
	b.delay_ms = SLICE_MS;
	if (!b.only_force)
		return STEP_IDLE;
	b.why = "force over";
	return STEP_OVER;
}


/* The averages when a draw begins: what the cycle is judged against */
static void cycle_snapshot()
{
	for( int n = 0; n < BOARD_CELLS; ++n )
		b.start_x8[n] = n < pick.cells ? balpick::avg_x8(pick, n) : 0;
}


/* A cycle ended (capacitor empty): the next piece from how the cells moved */
static void adapt_after_cycle()
{
	balpick::PieceStep r = balpick::adapt_piece(piece_now, piece_cfg, b.start_x8, pick, b.cycle_src,
		b.cycle_dst, b.cycle_full, b.piece_drawn > 0 ? (uint32_t)b.piece_drawn : 0);
	piece_closed = r.closed_pct;
	if( r.why == balpick::PIECE_KEPT || r.why == balpick::PIECE_SMALL_GAP ) {
		piece_why = r.why;
		return;
	}
	char was[16], now[16];
	print_as(was, sizeof was, piece_now);
	print_as(now, sizeof now, r.piece);
	static const char *const what[] = { "", "", "doubled", "halved", "cut to a full fill" };
	log_printf("bal: piece %s -> %s (%s: gap closed %d %%, cell %d into %d)", was, now, what[r.why],
		r.closed_pct, b.cycle_src + 1, b.cycle_dst + 1);
	piece_now = r.piece;
	piece_why = r.why;
}


static Step step()
{
	uint32_t elapsed = run_ms();
	if( b.stop ) {
		b.why = "bal stop";
		return STEP_OVER;
	}
	if( b.ms && elapsed >= b.ms ) {
		b.why = "time";
		return STEP_OVER;
	}

	if (b.force && !forced && after_force() == STEP_OVER)
		return STEP_OVER;
	b.force = forced;

	// Off while idle (the task loop), or another command switched it off
	cells_begin();

	// A check's rest: no reading counts until it's over
	if( !(b.checking && elapsed < b.check_rest_until) )
		sample();

	if( elapsed >= b.next_settings ) {
		// Settings changed meanwhile (eeprom set) apply from here
		Conditions k = read_conditions(b.cells_override);
		int limit = max_ma();
		if( memcmp(&k, &b.k, sizeof k) || limit != b.limit ) {
			log_printf("bal: settings now %d mA (PA6 %d mV), %lu cells, switch %s, trigger %lu, start %lu, OVP %lu",
				balance_real_ma(limit), limit, (unsigned long)k.cells, k.on ? "on" : "off", (unsigned long)k.trigger,
				(unsigned long)k.start, (unsigned long)k.ovp);
			if( limit < b.limit ) {
				// Lower limit: ramp up again from the bottom
				b.c = Control();
			}
			b.k = k;
			b.limit = limit;
		}
		b.next_settings = elapsed + SETTINGS_MS;
		// The wire verdict follows the cells' average (throttled: the
		// original redoes it on every balancing decision)
		uint32_t sum = 0;
		for( int n = 0; n < (int)b.k.cells; ++n )
			sum += b.mv[n];
		Wire w = wire;
		wire_bad = wire_judge(w, b.k.cells ? sum / b.k.cells : 0, (int)b.k.cells);
	}

	// The original's FUN_0800c476, on the averages
	uint32_t spread = balpick::spread_x8(pick);	// 1/8 mV
	// Forced: down to the readings' noise, whatever the trigger
	uint32_t trigger_mv = b.force ? balpick::STOP_MIN_MV : b.k.trigger;
	uint32_t trigger = trigger_mv * 8, stop = balpick::stop_mv(trigger_mv) * 8;
	const char *blocked = nullptr;
	uint8_t wait = FORCE_WAIT_NONE;
	update_pack();
	if( !b.k.on && !b.force )
		blocked = "switch off";
	else if( !protect_cells_ok() ) {
		blocked = "cell reading invalid";
		wait = FORCE_WAIT_CELLS;
	} else if( wire_bad ) {
		blocked = "wire resistance abnormal";
		wait = FORCE_WAIT_WIRE;
		if( xTaskGetTickCount() - wire.at >= pdMS_TO_TICKS(WIRE_RETRY_MS) )
			wire_request = true;
	} else if (!b.force && (blocked = mode_blocked())) {
		// the mode's reason
	} else if( pick.count < balpick::SAMPLES ) {
		// Not enough readings yet (at the start, or in a check's rest):
		// nothing to judge the voltages on
		if( !b.active ) {
			blocked = "averaging";
			wait = FORCE_WAIT_AVERAGING;
		}
	} else if( !b.active && spread < trigger ) {
		if (b.force) {
			force_end(FORCE_END_BALANCED);
			b.state = "balanced";
			return after_force();
		}
		blocked = "under the trigger";
	} else if( !b.force && balpick::max_mv(pick) < b.k.start )
		blocked = "under the start voltage";
	else if( balpick::min_mv(pick) >= b.k.ovp ) {
		blocked = "lowest at OVP";
		wait = FORCE_WAIT_OVP;
	} else if (b.force && balpick::max_mv(pick) <= b.k.uvp) {
		// Every push gives back less than was drawn: not from empty cells
		blocked = "highest at UVP";
		wait = FORCE_WAIT_UVP;
	}
	if (b.force)
		force_wait = wait;
	if( blocked ) {
		if( b.active )
			log_printf("bal: %s", blocked);
		b.active = false;
		b.checking = false;
		b.state = blocked;
		b.dir = &DRAW;
		b.c = Control();
		b.delay_ms = SLICE_MS;
		return STEP_IDLE;
	}
	if( !b.active ) {
		b.active = true;
		b.next_check = elapsed + CHECK_GAP_MS;
		balpick::restart(pick);
		b.piece_drawn = 0;
		b.cycle_full = false;
		b.cycle_src = b.cycle_dst = -1;
		cycle_snapshot();
		b.hi = pick.hi < 0 ? 0 : pick.hi;
		b.lo = pick.lo < 0 ? 0 : pick.lo;
		log_printf("bal: spread %lu.%lu mV, from cell %d into cell %d", (unsigned long)(spread / 8),
			(unsigned long)(spread % 8 * 10 / 8), b.hi + 1, b.lo + 1);
	}

	// Looks done: check it at rest
	if( !b.checking && spread < stop && elapsed >= b.next_check ) {
		b.checking = true;
		b.check_rest_until = elapsed + REST_MS;
		balpick::clear_samples(pick);
	}
	if( b.checking ) {
		b.state = "checking at rest";
		b.delay_ms = CHECK_MS;
		if( elapsed < b.check_rest_until || pick.count < balpick::SAMPLES )
			return STEP_IDLE;
		b.checking = false;
		b.next_check = elapsed + CHECK_GAP_MS;
		if( spread < stop ) {
			log_printf("bal: balanced, spread %lu.%lu mV at rest", (unsigned long)(spread / 8),
				(unsigned long)(spread % 8 * 10 / 8));
			b.state = "balanced";
			if (b.force) {
				force_end(FORCE_END_BALANCED);
				return after_force();
			}
			b.active = false;
			b.dir = &DRAW;
			b.c = Control();
			b.delay_ms = SLICE_MS;
			return STEP_IDLE;
		}
	}

	b.state = b.dir->name;
	uint32_t slice = SLICE_MS;
	if( b.ms && b.ms - elapsed < slice )
		slice = b.ms - elapsed;
	int cell = b.dir == &DRAW ? b.hi : b.lo;
	if( freq_changed ) {
		// Another frequency: the same duty is another current
		freq_changed = false;
		b.c = Control();
	}
	Result r = burst(*b.dir, cell, slice, b.limit, false, false, b.c);
	if( b.dir == &DRAW )
		balpick::drew(pick, cell);
	else
		balpick::pushed_into(pick, cell);
	b.last_ma = (int)(r.mas * 1000 / (slice ? (long)slice : 1));
	// Real mA*s: the fit has an offset, so each step is converted
	if( b.dir == &DRAW ) {
		b.drawn += r.real_mas;
		b.piece_drawn -= r.real_mas;
		b.cycle_src = pick.lead;	// the group's highest: judged on it
	} else {
		b.pushed += r.real_mas;
		b.cycle_dst = cell;
	}

	// A fault ends only this burst (the original has no such stop at all):
	// pause a slice, ramp from the bottom. Many in a row end the run
	if( r.stop == STOP_FAULT ) {
		++b.faults_total;
		if( ++b.faults >= MAX_FAULTS ) {
			if (b.force) {
				// Only the force: balancing by the settings goes on
				log_printf("bal: %d faults in a row, last: %s", b.faults, r.why);
				force_end(FORCE_END_FAULTS);
				b.state = r.why;
				return after_force();
			}
			b.why = r.why;
			log_printf("bal: %d faults in a row, last: %s: stopped", b.faults, r.why);
			return STEP_OVER;
		}
		log_printf("bal: %s cell %d: %s, again after a pause", b.dir->name,
			(b.dir == &DRAW ? b.hi : b.lo) + 1, r.why);
		b.c = Control();
		b.state = r.why;
		if (b.force)
			force_wait = FORCE_WAIT_FAULT;
		b.delay_ms = SLICE_MS;
		return STEP_IDLE;
	}
	b.faults = 0;
	if( !piece_now )
		piece_now = balpick::clamp_piece(piece_cfg.start, piece_cfg);
	if( r.stop != STOP_DONE && b.dir == &DRAW && b.piece_drawn >= (long)piece_now ) {
		// The piece is drawn: push it, as after a full capacitor. Not
		// logged (every few seconds on small cells): counted
		++b.pieces;
		b.by_piece = true;
		b.dir = &PUSH;
		b.c = Control();
		balpick::full(pick);
		b.state = b.dir->name;
	} else if( r.stop == STOP_DONE ) {
		if( b.dir == &DRAW ) {
			++b.fills;
			b.by_piece = false;
			b.cycle_full = true;
			b.dir = &PUSH;
			balpick::full(pick);
		} else {
			++b.empties;
			adapt_after_cycle();
			b.dir = &DRAW;
			b.piece_drawn = 0;
			b.cycle_full = false;
			b.cycle_src = b.cycle_dst = -1;
			balpick::empty(pick);
			cycle_snapshot();
		}
		b.state = b.dir->name;
		// After a piece the push's end isn't logged either
		bool quiet = b.dir == &DRAW && b.by_piece;
		if( !quiet )
			log_printf("bal: %s", r.why);
	}
	return STEP_SLICE;
}


/*
 * Wire resistance scan, as the original (task_SampleBalance -> 0800c3b6,
 * FUN_0800c130, FUN_0800c2e4, FUN_0800c234): empty the capacitor into the
 * lowest cell, then per cell ramp a draw up to the max balance current and
 * read the cell 5 times under it: R = (unloaded - loaded) / cell current.
 * Shown, and a wire judged abnormal blocks balancing (wire_judge); the
 * compensation uses the settings 34.. (cells.cpp).
 *
 * The number is the original's: per read |drop| [mV] * 1000 / its balance
 * "mA" (jk_ma), the mean of 5, divided by 4 (15.41 FUN_0800c234, V21.02
 * 0x0800cac2). Not real mOhm: the drop is the whole path's, the board's
 * switches and diodes included, so all cells read about the same plus
 * their wires
 */
/* One cell, under hw_lock(). 0 mOhm and a reason when it can't; drop:
 * the mean drop, mV */
static uint16_t wire_cell(int n, int limit, const char *&why, uint16_t &drop_mv)
{
	why = nullptr;
	drop_mv = 0;
	uint32_t before = cell_read_raw_mv(n);
	if( before < CELL_MIN_MV || before > CELL_MAX_MV ) {
		why = "cell out of range";
		return 0;
	}

	int base = current_reading();
	cell_select(n);
	shiftreg_write(cell_bits(n) | SR_BALANCE | SR_MEASURE);
	vTaskDelay(pdMS_TO_TICKS(5));

	// Ramp as the balancer does (the original: 20 %, +5 % every 20 ms)
	long sum = 0, drops = 0;
	int reads = 0;
	for( uint32_t pct = 5;; ++pct ) {
		if( pct > DRAW.max_pct ) {
			why = "current not reached (capacitor full?)";
			break;
		}
		set_duty(DRAW, pct);
		vTaskDelay(pdMS_TO_TICKS(10));
		int i = abs(to_ma(current_reading() - base));
		if( i > HARD_LIMIT_MA ) {
			why = "over the hard limit";
			break;
		}
		if( i < limit )
			continue;

		for( ; reads < WIRE_READS; ++reads ) {
			uint32_t loaded = cell_read_selected_mv();
			int ma = abs(to_ma(current_reading() - base));
			if( ma < limit / 2 ) {
				why = "current dropped";
				break;
			}
			int drop = (int)before - (int)loaded;
			if( balance_real_ma(ma) < 20 ) {
				why = "current too small";
				break;
			}
			sum += (long)abs(drop) * 1000 / jk_ma(ma);
			drops += abs(drop);
		}
		break;
	}

	// As a burst ends: PWM off, 3 ms, converter off, 2 ms
	pwm_off();
	vTaskDelay(pdMS_TO_TICKS(3));
	shiftreg_write(cell_bits(n));
	vTaskDelay(pdMS_TO_TICKS(2));
	cell_deselect(n);

	if( why )
		return 0;
	drop_mv = (uint16_t)(drops / WIRE_READS);
	long r = sum / WIRE_READS / 4;
	return (uint16_t)(r > 65535 ? 65535 : r);
}


/* The whole scan, from the balancer task: hw_lock() per step, so the
 * protection keeps reading in between */
static void wire_scan()
{
	wire_request = false;
	wire.state = "emptying the capacitor";
	log_printf("wire: scan, emptying the capacitor first");

	hw_lock();
	cells_enable(true);
	vTaskDelay(pdMS_TO_TICKS(10));
	Conditions k = read_conditions(0);
	int limit = max_ma();
	int lo = 0;
	uint32_t mv[BOARD_CELLS] = {};
	for( int n = 0; n < (int)k.cells; ++n ) {
		mv[n] = cell_read_raw_mv(n);
		if( mv[n] < mv[lo] )
			lo = n;
	}
	hw_unlock();

	// As FUN_0800c130: push into the lowest cell until "empty" (the
	// interlock stops it at ~0.92 V), so the draws have room
	Control c;
	for( int s = 0; s < WIRE_EMPTY_S; ++s ) {
		hw_lock();
		Result r = burst(PUSH, lo, SLICE_MS, limit, false, false, c);
		hw_unlock();
		vTaskDelay(1);
		if( r.stop == STOP_DONE )
			break;
		if( r.stop == STOP_FAULT ) {
			log_printf("wire: emptying stopped: %s", r.why);
			break;
		}
	}

	wire.state = "measuring";
	Wire w;
	w.limit = limit;
	for( int n = 0; n < (int)k.cells; ++n ) {
		hw_lock();
		w.mohm[n] = wire_cell(n, limit, w.why[n], w.drop[n]);
		hw_unlock();
		vTaskDelay(pdMS_TO_TICKS(2));
	}
	hw_lock();
	shiftreg_write(0);
	cells_enable(false);
	hw_unlock();

	w.done = true;
	w.state = "done";
	w.at = xTaskGetTickCount();
	uint32_t sum = 0;
	for( int n = 0; n < (int)k.cells; ++n )
		sum += mv[n];
	w.abnormal = wire_judge(w, k.cells ? sum / k.cells : 0, (int)k.cells);
	wire = w;
	wire_bad = w.abnormal;
	log_printf("wire: done at %d mA (PA6 %d mV), abnormal 0x%02lx", balance_real_ma(limit), limit,
		(unsigned long)w.abnormal);
}


bool balance_wire(uint16_t mohm[BOARD_CELLS], uint32_t &abnormal)
{
	taskENTER_CRITICAL();
	bool done = wire.done;
	memcpy(mohm, wire.mohm, sizeof wire.mohm);
	abnormal = wire_bad;
	taskEXIT_CRITICAL();
	return done;
}


void balance_wire_rescan()
{
	wire_request = true;
	if( task )
		xTaskNotifyGive(task);
}


void wire_command(int argc, char **argv)
{
	if( argc == 2 && !strcmp(argv[1], "scan") ) {
		balance_wire_rescan();
		console_printf("wire: scan requested (log shows the result)\r\n");
		return;
	}
	if( argc != 1 ) {
		console_printf("wire [scan]\r\n");
		return;
	}
	console_printf("wire: %s", wire.state);
	if( wire.done )
		console_printf(", %lu s ago", (unsigned long)((xTaskGetTickCount() - wire.at) / configTICK_RATE_HZ));
	console_printf("\r\n");
	if( !wire.done )
		return;
	console_printf("  at %d mA (PA6 %d mV); abnormal: drop over min(avg - 1200, %d) or under %d mV\r\n",
		balance_real_ma(wire.limit), wire.limit, 4 * jk_ma(wire.limit), jk_ma(wire.limit) / 50);
	for( int n = 0; n < BOARD_CELLS; ++n ) {
		uint32_t set = setting::read(setting::WIRE_UOHM, n);
		console_printf("  cell %d: ", n + 1);
		if( wire.why[n] )
			console_printf("--  (%s)", wire.why[n]);
		else
			console_printf("%4u mOhm (as JK), drop %3u mV%s", wire.mohm[n], wire.drop[n],
				wire_bad & (1u << n) ? "  ABNORMAL" : "");
		console_printf("   setting %lu.%03lu mOhm\r\n", (unsigned long)(set / 1000), (unsigned long)(set % 1000));
	}
}


/* A fresh run in b; the task still has to be told. Under hw_lock() */
static void prepare(uint32_t s, uint32_t cells_override, const Conditions &k)
{
	Balancer fresh;
	fresh.running = true;
	fresh.ms = s * 1000;
	fresh.limit = max_ma();
	fresh.k = k;
	fresh.cells_override = cells_override;
	fresh.started = xTaskGetTickCount();
	fresh.state = "starting";
	b = fresh;
	balpick::reset(pick, (int)k.cells);
}


static void balance_task(void *)
{
	// As the original: balancing from power-up, whenever the settings
	// allow it (switch 30 and the rest, re-read every 5 s). "bal stop"
	// ends it until "bal start"
	hw_lock();
	load_mode();
	load_piece();
	prepare(0, 0, read_conditions(0));
	hw_unlock();
	log_printf("bal: running (switch %s)", b.k.on ? "on" : "off");

	for( bool first = true;; first = false ) {
		if( !first )
			ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
		if( wire_request ) {
			wire_scan();
			b.c = Control();
		}
		if( !b.running )
			continue;

		hw_lock();
		cells_enable(true);
		vTaskDelay(pdMS_TO_TICKS(10));
		for( int n = 0; n < BOARD_CELLS; ++n )
			b.first[n] = n < (int)b.k.cells ? cell_read_mv(n) : 0;
		hw_unlock();

		for( ;; ) {
			if( wire_request ) {
				wire_scan();
				b.c = Control();
			}
			hw_lock();
			Step st = step();
			bool idle = st == STEP_IDLE;
			// Waiting a slice: the measurement off meanwhile (cells.h)
			if (idle)
				cells_enable(false);
			hw_unlock();
			if( st == STEP_OVER )
				break;
			// Idle: wait a slice. Else just let a waiting command in
			uint32_t wait = idle ? b.delay_ms : 1;
			vTaskDelay(pdMS_TO_TICKS(wait));
			if( idle )
				b.idle_ms += wait;
		}

		hw_lock();
		pwm_off();
		shiftreg_write(0);
		cells_enable(false);
		b.ended_ms = run_ms();
		b.running = false;
		b.state = "stopped";
		if (forced)
			force_end(FORCE_END_STOPPED);	// "bal stop"
		hw_unlock();
		log_printf("bal: done (%s), drawn %ld, pushed %ld mAs, full %d, empty %d",
			b.why, -b.drawn, b.pushed, b.fills, b.empties);
	}
}


bool balance_force(bool on, const char *&why)
{
	if (!on) {
		if (forced)
			force_end(FORCE_END_STOPPED);
		return true;
	}
	if (!task) {
		why = "no balancer task";
		return false;
	}
	if (b.running && b.stop) {
		why = "the balancer is just stopping";
		return false;
	}
	if (forced)
		return true;
	if (!b.running) {
		// After "bal stop" or faults: a run of its own
		Conditions k = read_conditions(0);
		if (k.cells < 2) {
			why = "no cell count in the EEPROM";
			return false;
		}
		prepare(0, 0, k);
		b.only_force = true;
	}
	forced = true;
	force_wait = FORCE_WAIT_AVERAGING;
	log_printf("bal: forced, whatever the settings");
	xTaskNotifyGive(task);
	return true;
}


void balance_force_state(bool &on, uint8_t &wait, uint8_t &ended)
{
	taskENTER_CRITICAL();
	on = forced;
	wait = force_wait;
	ended = force_ended;
	taskEXIT_CRITICAL();
}


static void start(uint32_t s, uint32_t cells_override, const Conditions &k)
{
	if( !task ) {
		console_printf("bal: no task\r\n");
		return;
	}
	prepare(s, cells_override, k);
	xTaskNotifyGive(task);
	char len[16] = "until stopped";
	if( s )
		snprintf(len, sizeof len, "%lu s", (unsigned long)s);
	console_printf("bal: started, %s, %d mA (PA6 %d mV), %lu cells, switch %s, trigger %lu mV, start %lu mV, OVP %lu mV\r\n",
		len, balance_real_ma(b.limit), b.limit, (unsigned long)k.cells, k.on ? "on" : "off",
		(unsigned long)k.trigger, (unsigned long)k.start, (unsigned long)k.ovp);
}


/* Real cell wire current from a PA6 reading (mV, signed), fitted to
 * clamp meter readings on the 40 A board (draws, 400..1300 mV, +-15 mA):
 * mA = 0.416 * mV - 81, nothing under ~195 mV. Other boards: board.h */
int balance_real_ma(int pa6_mv)
{
	int mag = abs(pa6_mv) * BOARD_BAL_MA_PER_V / 1000 - BOARD_BAL_MA_OFFSET;
	if( mag < 0 )
		mag = 0;
	return pa6_mv < 0 ? -mag : mag;
}


int balance_action(int &ma, uint8_t &draw, uint8_t &push)
{
	if( !b.running || !b.state || (b.state != DRAW.name && b.state != PUSH.name) ) {
		ma = 0;
		draw = push = 0;
		return 0;
	}
	ma = b.last_ma;
	draw = (uint8_t)(b.hi + 1);
	push = (uint8_t)(b.lo + 1);
	return b.dir == &DRAW ? 2 : 1;
}


bool balance_running()
{
	return b.running;
}


/* The mode and the pack state: one status line */
static void mode_status()
{
	char w[40];
	when_text(mode.when, w, sizeof w);
	console_printf("         mode: %s; idle under %u mA for %u s; pack %s", w, mode.idle_ma,
		mode.settle_s, PACK_NAMES[pack]);
	if (pack == PACK_SETTLING) {
		uint32_t s = (xTaskGetTickCount() - idle_since) * portTICK_PERIOD_MS / 1000;
		console_printf(", %lu s left", (unsigned long)(mode.settle_s > s ? mode.settle_s - s : 0));
	}
	console_printf("\r\n");
}


void balance_status()
{
	if( !b.state ) {
		console_printf("Balance  never started (bal start)\r\n");
		return;
	}
	uint32_t t = (b.running ? run_ms() : b.ended_ms) / 1000;
	if( b.running ) {
		console_printf("Balance  %s%s, %lu s", forced ? "forced: " : "", b.state, (unsigned long)t);
		if( b.ms )
			console_printf(" of %lu", (unsigned long)(b.ms / 1000));
		console_printf("\r\n");
		uint32_t hi8 = balpick::avg_x8(pick, b.hi), lo8 = balpick::avg_x8(pick, b.lo);
		uint32_t sp8 = balpick::spread_x8(pick);
		uint32_t trigger = forced ? balpick::STOP_MIN_MV : b.k.trigger;
		console_printf("         from cell %d (%lu.%lu mV)%s  into cell %d (%lu.%lu mV)%s, spread %lu.%lu mV"
			" (averages; start %lu, stop under %lu)\r\n",
			b.hi + 1, (unsigned long)(hi8 / 8), (unsigned long)(hi8 % 8 * 10 / 8), b.dir == &DRAW ? " <-" : "",
			b.lo + 1, (unsigned long)(lo8 / 8), (unsigned long)(lo8 % 8 * 10 / 8), b.dir == &PUSH ? " <-" : "",
			(unsigned long)(sp8 / 8), (unsigned long)(sp8 % 8 * 10 / 8), (unsigned long)trigger,
			(unsigned long)balpick::stop_mv(trigger));
		if( pick.group & (pick.group - 1) ) {
			// More than one: the draw takes turns
			console_printf("         drawing in turn from cells");
			for( int n = 0; n < pick.cells; ++n )
				if( pick.group >> n & 1 )
					console_printf(" %d", n + 1);
			console_printf(" (within %lu mV of cell %d)\r\n", (unsigned long)BOARD_CELL_NOISE_MV, pick.lead + 1);
		}
		if( pick.pgroup & (pick.pgroup - 1) ) {
			console_printf("         pushing in turn into cells");
			for( int n = 0; n < pick.cells; ++n )
				if( pick.pgroup >> n & 1 )
					console_printf(" %d", n + 1);
			console_printf(" (within %lu mV of cell %d, under the mean)\r\n",
				(unsigned long)BOARD_CELL_NOISE_MV, pick.plead + 1);
		}
		// Commands run between slices: the mean of the last one
		console_printf("         current %d mA at the cell (PA6 %d mV, last 1 s)\r\n",
			balance_real_ma(b.last_ma), b.last_ma);
	} else {
		console_printf("Balance  stopped (%s) after %lu s\r\n", b.why, (unsigned long)t);
	}
	console_printf("         drawn %ld mAs, pushed %ld mAs, full %d, pieces %d, empty %d, faults %d, idle %lu s\r\n",
		-b.drawn, b.pushed, b.fills, b.pieces, b.empties, b.faults_total, (unsigned long)(b.idle_ms / 1000));
	piece_status();
	freq_status();
	mode_status();
}


static bool parse_cell(const char *s, int &n)
{
	char *end;
	long v = strtol(s, &end, 10);
	if( *end || v < 1 || v > BOARD_CELLS )
		return false;
	n = (int)v - 1;
	return true;
}


void balance_command(int argc, char **argv)
{
	if( argc == 3 && !strcmp(argv[1], "extra") ) {
		extra_bits = strtoul(argv[2], nullptr, 16) & 0xffffff;
		console_printf("bal: extra 595 bits %06lx during bursts\r\n", (unsigned long)extra_bits);
		return;
	}
	if( argc == 1 || (argc == 2 && !strcmp(argv[1], "status")) ) {
		balance_status();
		if( !b.running )
			console_printf("         PA6 %d mV (PWMs off)\r\n", current_reading());
		return;
	}
	if( argc == 2 && !strcmp(argv[1], "stop") ) {
		if( !b.running ) {
			console_printf("bal: not running\r\n");
			return;
		}
		// The task sees it after this command lets go of the lock
		b.stop = true;
		console_printf("bal: stopping\r\n");
		return;
	}

	if (!strcmp(argv[1], "force")) {
		bool on = argc == 2;
		if (!on && (argc != 3 || strcmp(argv[2], "stop")))
			goto usage;
		const char *why = "";
		if (balance_force(on, why))
			console_printf("bal: %s\r\n", on ? "forced, whatever the settings" : "by the settings");
		else
			console_printf("bal: %s\r\n", why);
		return;
	}
	if (!strcmp(argv[1], "mode") || !strcmp(argv[1], "idle")) {
		BalanceMode m = mode;
		bool idle = !strcmp(argv[1], "idle");
		if (argc == 2) {
			mode_status();
			return;
		}
		if (idle) {
			char *end;
			unsigned long ma = strtoul(argv[2], &end, 10);
			if (*end || argc > 4)
				goto usage;
			unsigned long s = m.settle_s;
			if (argc == 4) {
				s = strtoul(argv[3], &end, 10);
				if (*end)
					goto usage;
			}
			m.idle_ma = ma > 0xffff ? 0xffff : (uint16_t)ma;
			m.settle_s = s > 0xffff ? 0xffff : (uint16_t)s;
		} else {
			if (argc != 3)
				goto usage;
			m.when = 0;
			if (!strcmp(argv[2], "all"))
				m.when = BAL_WHEN_ALL;
			else {
				for (const char *c = argv[2]; *c; ++c) {
					if (*c == 'c')
						m.when |= BAL_WHEN_CHARGE;
					else if (*c == 'i')
						m.when |= BAL_WHEN_IDLE;
					else if (*c == 'd')
						m.when |= BAL_WHEN_DISCHARGE;
					else
						goto usage;
				}
			}
		}
		if (!balance_mode_valid(m))
			goto usage;
		if (!balance_set_mode(m)) {
			console_printf("bal: EEPROM write failed\r\n");
			return;
		}
		mode_status();
		return;
	}
	if (!strcmp(argv[1], "freq")) {
		if (argc == 2) {
			freq_status();
			return;
		}
		if (argc != 4)
			goto usage;
		bool draw = !strcmp(argv[2], "draw"), push = !strcmp(argv[2], "push");
		char *end;
		unsigned long khz = strtoul(argv[3], &end, 10);
		if (!(draw || push) || *end || !*argv[3])
			goto usage;
		if (draw ? khz < DRAW_KHZ_MIN || khz > DRAW_KHZ_MAX : khz < PUSH_KHZ_MIN || khz > PUSH_KHZ_MAX)
			goto usage;
		set_freq(draw ? DRAW : PUSH, (uint32_t)khz);
		freq_status();
		return;
	}
	if (!strcmp(argv[1], "piece")) {
		if (argc == 2) {
			piece_status();
			return;
		}
		if (argc != 4)
			goto usage;
		balpick::PieceCfg c = piece_cfg;
		const char *what = argv[2];
		uint32_t v;
		if (!strcmp(what, "grow")) {
			char *end;
			v = strtoul(argv[3], &end, 10);
			if (*end || v < 1 || v > 100)
				goto usage;
			c.grow_pct = v;
		} else if (!strcmp(what, "max") && !strcmp(argv[3], "full")) {
			c.max = 0;
		} else if (parse_as(argv[3], v) && (!strcmp(what, "start") || !strcmp(what, "min") || !strcmp(what, "max"))) {
			if (what[1] == 't')
				c.start = v;
			else if (what[1] == 'i')
				c.min = v;
			else
				c.max = v;
		} else {
			goto usage;
		}
		if (!piece_cfg_valid(c)) {
			console_printf("bal piece: needs min <= start <= max (max: full or a size)\r\n");
			return;
		}
		if (!save_piece(c)) {
			console_printf("bal: EEPROM write failed\r\n");
			return;
		}
		piece_status();
		return;
	}
	if( !strcmp(argv[1], "start") ) {
		// bal start [s] [cells]: conditions from the EEPROM settings
		if( b.running ) {
			console_printf("bal: already running (bal stop)\r\n");
			return;
		}
		uint32_t s = argc > 2 ? strtoul(argv[2], nullptr, 0) : 0;
		uint32_t cells = argc > 3 ? strtoul(argv[3], nullptr, 0) : 0;
		if( argc > 4 || s > 86400 || (argc > 3 && (cells < 2 || cells > BOARD_CELLS)) )
			goto usage;
		Conditions k = read_conditions(cells);
		if( k.cells < 2 ) {
			console_printf("bal: cell count %lu in the EEPROM (setting 27), give [cells]\r\n",
				(unsigned long)k.cells);
			return;
		}
		start(s, cells, k);
		return;
	}

	{
		// Single bursts, with a trace
		bool hold = !strcmp(argv[argc - 1], "hold");
		if( hold )
			--argc;
		bool draw = !strcmp(argv[1], "draw"), push = !strcmp(argv[1], "push");
		int n;
		if( !(draw || push) || argc < 3 || !parse_cell(argv[2], n) )
			goto usage;
		if( b.running ) {
			console_printf("bal: balancing is running (bal stop)\r\n");
			return;
		}
		uint32_t ms = argc > 3 ? strtoul(argv[3], nullptr, 0) : 1000;
		int limit = argc > 4 ? atoi(argv[4]) : max_ma();
		if( ms < 10 || ms > 60000 || limit < 50 || limit > max_ma() )
			goto usage;
		cells_enable(true);
		vTaskDelay(pdMS_TO_TICKS(10));
		Control c;
		burst(draw ? DRAW : PUSH, n, ms, limit, hold, true, c);
		pwm_off();
		shiftreg_write(0);
		cells_enable(false);
		return;
	}

usage:
	// One line a call: console_printf() cuts at 192 characters
	console_printf("bal [status] | bal start [s] [cells] | bal stop | bal force [stop]\r\n");
	console_printf("    | bal draw|push <cell> [ms] [limit] [hold]\r\n");
	console_printf("    | bal mode [all | letters c i d: charging, idle, discharging]\r\n");
	console_printf("    | bal idle <mA %d..%d> [settle s 0..%d]\r\n", BAL_IDLE_MA_MIN, BAL_IDLE_MA_MAX,
		BAL_SETTLE_S_MAX);
	console_printf("    | bal piece [start|min <As> | max <As>|full | grow <%% 1..100>]\r\n");
	console_printf("    | bal freq [draw <kHz %d..%d> | push <kHz %d..%d>]   (until reboot)\r\n", DRAW_KHZ_MIN,
		DRAW_KHZ_MAX, PUSH_KHZ_MIN, PUSH_KHZ_MAX);
	console_printf("s 0..86400 (0: until stopped), cells 2..8 (EEPROM), ms 10..60000,\r\n");
	console_printf("limit 50..%d PA6 mV (EEPROM setting 18: %d mA real)\r\n", max_ma(), balance_real_ma(max_ma()));
}
