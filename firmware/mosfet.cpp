#include <string.h>

#include <stdlib.h>

#include <libopencm3/cm3/cortex.h>
#include <libopencm3/cm3/dwt.h>
#include <libopencm3/stm32/exti.h>
#include <libopencm3/cm3/nvic.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>

#include "console.h"
#include "log.h"
#include <FreeRTOS.h>
#include <task.h>
#include "mosfet.h"
#include "precharge.h"
#include "protect.h"
#include "settings.h"
#include "shiftreg.h"

#define CHG_PORT  GPIOA
#define CHG_PIN   GPIO12
#define DSG_PORT  GPIOB
#define DSG_PIN   GPIO5		/* active low */
#define HEAT_PORT GPIOC
#define HEAT_PIN  GPIO15
#define SCP_PORT  GPIOB
#define SCP_PIN   GPIO0		/* low = discharge short circuit */
#define COC_PORT  GPIOB
#define COC_PIN   GPIO3		/* low = charge overcurrent */


/* chg and dsg: also written by the comparator ISRs (protect.cpp) */
static volatile bool chg, dsg, pre, heat;


static void keep_bit(uint32_t bit, bool on)
{
	uint32_t k = shiftreg_keep();
	shiftreg_set_keep(on ? k | bit : k & ~bit);
}


void mosfet_init()
{
	rcc_periph_clock_enable(RCC_GPIOA);
	rcc_periph_clock_enable(RCC_GPIOB);
	rcc_periph_clock_enable(RCC_GPIOC);

	// Off levels first, then outputs
	gpio_clear(CHG_PORT, CHG_PIN);
	gpio_set_mode(CHG_PORT, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, CHG_PIN);
	gpio_set(DSG_PORT, DSG_PIN);
	gpio_set_mode(DSG_PORT, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, DSG_PIN);
	gpio_clear(HEAT_PORT, HEAT_PIN);
	gpio_set_mode(HEAT_PORT, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, HEAT_PIN);

	// Comparator outputs. PB0 is also on the ADC list: digital input here
	gpio_set_mode(SCP_PORT, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, SCP_PIN | COC_PIN);
}


void mosfet_charge(bool on)
{
	on = on && !NOSWITCH;	// measuring build (Makefile)
	chg = on;
	if( on )
		gpio_set(CHG_PORT, CHG_PIN);
	else
		gpio_clear(CHG_PORT, CHG_PIN);
}


void mosfet_discharge(bool on)
{
	on = on && !NOSWITCH;
	dsg = on;
	if( on )
		gpio_clear(DSG_PORT, DSG_PIN);
	else
		gpio_set(DSG_PORT, DSG_PIN);
}


void mosfet_precharge(bool on)
{
	on = on && !NOSWITCH;
	pre = on;
	keep_bit(SR_PRECHARGE, on);
}


void mosfet_heater(bool on)
{
	on = on && !NOSWITCH;
	heat = on;
	keep_bit(SR_HEATER, on);
	if( on )
		gpio_set(HEAT_PORT, HEAT_PIN);
	else
		gpio_clear(HEAT_PORT, HEAT_PIN);
}


MosState mosfet_state()
{
	MosState s;
	s.charge = chg;
	s.discharge = dsg;
	s.precharge = pre;
	s.heater = heat;
	s.short_circuit = !gpio_get(SCP_PORT, SCP_PIN);
	s.charge_overcurrent = !gpio_get(COC_PORT, COC_PIN);
	return s;
}


void mosfet_all_off()
{
	mosfet_charge(false);
	mosfet_discharge(false);
	mosfet_precharge(false);
	mosfet_heater(false);
}


/* Auto mode switches charge / discharge back on while allowed */
static void warn_auto()
{
	if (protect_auto())
		console_printf("mos: note: protection is in auto mode and switches it back on;"
			" prot auto off, or the switch: eeprom set 28|29 0 (charge|discharge)\r\n");
}


static void status()
{
	bool scp = !gpio_get(SCP_PORT, SCP_PIN);
	bool coc = !gpio_get(COC_PORT, COC_PIN);
	console_printf("charge %s  discharge %s  precharge %s  heater %s\r\n",
		chg ? "ON" : "off", dsg ? "ON" : "off", pre ? "ON" : "off", heat ? "ON" : "off");
	console_printf("PB0 short circuit: %s   PB3 charge overcurrent: %s\r\n",
		scp ? "TRIPPED (low)" : "ok (high)", coc ? "TRIPPED (low)" : "ok (high)");
}


/* Pulse test (mos pulse): see mosfet.h */
#define PULSE_MAX_US   50
#define PULSE_MAX      60000
#define GAP_MIN_US     20
#define GAP_MAX_US     100000
#define BURST_MAX_MS   30000	// the console (and hw_lock) is held meanwhile
#define LISTED         20		// pulses listed one by one, at most
/* The gate lags PB5 by ~13 us (scope, this board): current flows after the
 * pin is released, so the comparator is watched this long after too */
#define TAIL_US        50

static void delay_cycles(uint32_t cycles)
{
	uint32_t start = dwt_read_cycle_counter();
	while (dwt_read_cycle_counter() - start < cycles);
}


static PulseResult pulse_once(uint32_t cycles, uint32_t tail);

PulseResult mosfet_pulse(uint32_t us)
{
	if (NOSWITCH)
		return { 0, false };	// measuring build: no pulse, no trip
	dwt_enable_cycle_counter();
	uint32_t mhz = rcc_ahb_frequency / 1000000;
	return pulse_once(us * mhz, TAIL_US * mhz);
}


/* One pulse, interrupts off, then TAIL_US more watching the comparator */
static PulseResult pulse_once(uint32_t cycles, uint32_t tail)
{
	PulseResult r = { 0, false };
	cm_disable_interrupts();
	uint32_t start = dwt_read_cycle_counter();
	GPIO_BRR(DSG_PORT) = DSG_PIN;		// on (active low)
	while (dwt_read_cycle_counter() - start < cycles)
		if (!(GPIO_IDR(SCP_PORT) & SCP_PIN)) {
			r.trip = dwt_read_cycle_counter() - start;
			r.during = true;
			break;
		}
	GPIO_BSRR(DSG_PORT) = DSG_PIN;		// off
	uint32_t off = dwt_read_cycle_counter();
	while (!r.trip && dwt_read_cycle_counter() - off < tail)
		if (!(GPIO_IDR(SCP_PORT) & SCP_PIN))
			r.trip = dwt_read_cycle_counter() - start;
	// A brief low the polls missed still latched the edge
	if (!r.trip && exti_get_flag_status(EXTI0))
		r.trip = dwt_read_cycle_counter() - start;
	if (r.trip == 0 && r.during)
		r.trip = 1;
	// Not a short: forget the comparator edge before the ISR sees it
	exti_reset_request(EXTI0);
	nvic_clear_pending_irq(NVIC_EXTI0_IRQ);
	cm_enable_interrupts();
	return r;
}


static void pulse_command(int argc, char **argv)
{
	uint32_t us = argc > 2 ? strtoul(argv[2], nullptr, 0) : 0;
	uint32_t count = argc > 3 ? strtoul(argv[3], nullptr, 0) : 1;
	uint32_t gap = argc > 4 ? strtoul(argv[4], nullptr, 0) : 1000;
	if (argc < 3 || argc > 5 || us < 1 || us > PULSE_MAX_US || count < 1 || count > PULSE_MAX
	    || gap < GAP_MIN_US || gap > GAP_MAX_US) {
		console_printf("mos pulse <us 1..%d> [count 1..%d] [gap_us %d..%d]\r\n", PULSE_MAX_US,
			PULSE_MAX, GAP_MIN_US, GAP_MAX_US);
		return;
	}
	if ((uint64_t)count * (us + gap) > (uint64_t)BURST_MAX_MS * 1000) {
		console_printf("refused: over %d ms in all\r\n", BURST_MAX_MS);
		return;
	}
	if (protect_auto()) {
		console_printf("refused: prot auto off first (auto mode would switch discharge on)\r\n");
		return;
	}
	if (dsg) {
		console_printf("refused: mos dsg off first\r\n");
		return;
	}
	const char *why = nullptr;
	if (!protect_discharge_allowed(&why)) {
		console_printf("refused: discharge blocked: %s (prot)\r\n", why);
		return;
	}
	if (!gpio_get(SCP_PORT, SCP_PIN)) {
		console_printf("refused: short circuit comparator low already\r\n");
		return;
	}

	dwt_enable_cycle_counter();
	uint32_t mhz = rcc_ahb_frequency / 1000000;
	uint32_t trips = 0, first = 0;
	console_printf("pulse: %lu us x %lu, %lu us apart\r\n", (unsigned long)us, (unsigned long)count,
		(unsigned long)gap);
	for (uint32_t k = 0; k < count; ++k) {
		PulseResult r = pulse_once(us * mhz, TAIL_US * mhz);
		uint32_t t = r.trip;
		bool low = !gpio_get(SCP_PORT, SCP_PIN);
		if (t) {
			++trips;
			if (!first)
				first = k + 1;
		}
		if (count <= LISTED)
			console_printf("  %3lu: %s%s\r\n", (unsigned long)(k + 1),
				!t ? "full length, no trip" : r.during ? "comparator tripped, pulse cut"
				: "comparator tripped after the pulse", low ? ", comparator still low" : "");
		if (t && count <= LISTED)
			console_printf("       at %lu.%02lu us from the start\r\n", (unsigned long)(t / mhz),
				(unsigned long)(t % mhz * 100 / mhz));
		if (low) {
			console_printf("stopped: the comparator stays low after pulse %lu (a real short?)\r\n",
				(unsigned long)(k + 1));
			break;
		}
		// The gap: busy under 2 ms (exact), else let the others run
		if (k + 1 < count) {
			if (gap < 2000)
				delay_cycles(gap * mhz);
			else
				vTaskDelay(pdMS_TO_TICKS(gap / 1000));
		}
	}
	console_printf("pulse: %lu tripped the comparator%s", (unsigned long)trips, trips ? ", first: " : "");
	if (trips)
		console_printf("pulse %lu", (unsigned long)first);
	console_printf("\r\n");
	log_printf("mos: pulse %lu us x %lu: %lu comparator trips", (unsigned long)us, (unsigned long)count,
		(unsigned long)trips);
}


void mos_command(int argc, char **argv)
{
	if (argc >= 2 && !strcmp(argv[1], "pulse")) {
		pulse_command(argc, argv);
		return;
	}
	if( argc == 1 ) {
		status();
		return;
	}
	if( argc == 2 && !strcmp(argv[1], "off") ) {
		precharge_abort();
		mosfet_all_off();
		log_printf("mos: all off");
		status();
		warn_auto();
		return;
	}

	bool on;
	if( argc == 3 && !strcmp(argv[2], "on") )
		on = true;
	else if( argc == 3 && !strcmp(argv[2], "off") )
		on = false;
	else {
		console_printf("mos [off | chg|dsg|pre|heat on|off | pulse <us> [count] [gap_us]]\r\n");
		return;
	}

	const char *what = argv[1];
	const char *why = nullptr;
	if( on && ((!strcmp(what, "chg") && !protect_charge_allowed(&why))
	        || (!strcmp(what, "dsg") && !protect_discharge_allowed(&why))) ) {
		console_printf("mos: %s blocked: %s (prot)\r\n", what, why);
		return;
	}
	if( !strcmp(what, "chg") )
		mosfet_charge(on);
	else if (!strcmp(what, "dsg") && on) {
		// Through the precharge, as auto mode does
		uint32_t ms = setting::read(setting::PRECHARGE_S) * 1000;
		if (dsg || !precharge_start(ms, "mos dsg on")) {
			console_printf("mos: dsg on already, or precharging\r\n");
			return;
		}
		if (ms)
			console_printf("mos: precharge %lu s, then discharge on (status shows it)\r\n",
				(unsigned long)(ms / 1000));
		else
			vTaskDelay(pdMS_TO_TICKS(10));	// the task switches it on
	} else if (!strcmp(what, "dsg")) {
		precharge_abort();
		mosfet_discharge(false);
	}
	else if( !strcmp(what, "pre") )
		mosfet_precharge(on);
	else if( !strcmp(what, "heat") )
		mosfet_heater(on);
	else {
		console_printf("mos: chg, dsg, pre or heat\r\n");
		return;
	}
	log_printf("mos: %s %s", what, on ? "on" : "off");
	status();
	if (!on && (!strcmp(what, "chg") || !strcmp(what, "dsg")))
		warn_auto();
}
