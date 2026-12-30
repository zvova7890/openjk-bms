#include <FreeRTOS.h>
#include <task.h>

#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>

#include "adc.h"
#include "console.h"
#include "format.h"
#include "log.h"
#include "scan.h"
#include "shiftreg.h"

/* A reading this far from the reference counts as changed */
#define CHANGED_MV 50

static uint32_t base[ADC_PINS];
static uint32_t single[SHIFTREG_BITS][ADC_PINS];


static uint32_t diff(uint32_t a, uint32_t b)
{
	return a > b ? a - b : b - a;
}


static void measure(uint32_t outputs, uint32_t settle_ms, uint32_t *mv)
{
	// The latch switches all outputs at once, no in-between states
	shiftreg_write(outputs);
	vTaskDelay(pdMS_TO_TICKS(settle_ms));
	adc_read_all_mv(mv);
}


static void print_header()
{
	console_printf("%-10s", "outputs");
	for( int i = 0; i < ADC_PINS; ++i )
		console_printf(" %6s", adc_pins[i].name);
	console_printf("  (mV, * = changed)\r\n");
}


static void print_row(const char *label, const uint32_t *mv, const uint32_t *ref)
{
	console_printf("%-10s", label);
	for( int i = 0; i < ADC_PINS; ++i )
		console_printf(" %5lu%c", (unsigned long)mv[i], ref && diff(mv[i], ref[i]) > CHANGED_MV ? '*' : ' ');
	console_printf("\r\n");
}


void scan_run(bool pairs, uint32_t settle_ms)
{
	log_printf("scan: %s, settle %lu ms", pairs ? "singles and pairs" : "singles", (unsigned long)settle_ms);
	console_printf("VDDA %lu mV\r\n", (unsigned long)adc_vdda_mv());

	print_header();
	measure(0, settle_ms, base);
	print_row("all 0", base, nullptr);

	char label[16];
	for( int n = 0; n < SHIFTREG_BITS; ++n ) {
		measure(1u << n, settle_ms, single[n]);
		format(label, sizeof(label), "Q%d", n);
		print_row(label, single[n], base);
	}

	if( pairs ) {
		console_printf("\r\nPairs that differ from both outputs alone:\r\n");
		print_header();

		int found = 0;
		uint32_t mv[ADC_PINS];
		for( int a = 0; a < SHIFTREG_BITS; ++a ) {
			for( int b = a + 1; b < SHIFTREG_BITS; ++b ) {
				measure((1u << a) | (1u << b), settle_ms, mv);

				bool interesting = false;
				for( int i = 0; i < ADC_PINS; ++i )
					interesting |= diff(mv[i], single[a][i]) > CHANGED_MV && diff(mv[i], single[b][i]) > CHANGED_MV;
				if( !interesting )
					continue;

				format(label, sizeof(label), "Q%d+Q%d", a, b);
				print_row(label, mv, base);
				++found;
			}
		}
		console_printf("%d pairs\r\n", found);
	}

	shiftreg_write(0);
	log_printf("scan: done, outputs back to 0 (keep bits on)");
}



/* MCU pins without a known job. Left out: ADC pins (measured), PA1 button,
 * PA2/3 Bluetooth, PA9-12 RS485/CAN transceivers, PA13/14 SWD, PA15 buzzer,
 * PB6/7 EEPROM, PB12-15 595 */
struct FreePin
{
	const char *name;
	uint32_t port;
	uint16_t bit;
};

static const FreePin free_pins[] = {
	{ "PB2", GPIOB, GPIO2 },
	{ "PB4", GPIOB, GPIO4 },
	{ "PB8", GPIOB, GPIO8 },
	{ "PB9", GPIOB, GPIO9 },
	{ "PB10", GPIOB, GPIO10 },
	{ "PB11", GPIOB, GPIO11 },
	{ "PC13", GPIOC, GPIO13 },
	{ "PC14", GPIOC, GPIO14 },
};


/* Level with the internal pull-up and the pull-down: both the same means
 * something outside holds the pin */
static void pin_idle(const FreePin &p, bool &with_up, bool &with_down)
{
	gpio_set_mode(p.port, GPIO_MODE_INPUT, GPIO_CNF_INPUT_PULL_UPDOWN, p.bit);
	gpio_set(p.port, p.bit);
	vTaskDelay(pdMS_TO_TICKS(5));
	with_up = gpio_get(p.port, p.bit);
	gpio_clear(p.port, p.bit);
	vTaskDelay(pdMS_TO_TICKS(5));
	with_down = gpio_get(p.port, p.bit);
}


static bool rows_differ(const uint32_t *a, const uint32_t *b)
{
	for( int i = 0; i < ADC_PINS; ++i )
		if( diff(a[i], b[i]) > CHANGED_MV )
			return true;
	return false;
}


void scan_gpio(uint32_t settle_ms)
{
	rcc_periph_clock_enable(RCC_GPIOA);
	rcc_periph_clock_enable(RCC_GPIOB);
	rcc_periph_clock_enable(RCC_GPIOC);
	log_printf("scan gpio: settle %lu ms", (unsigned long)settle_ms);

	// Reference: 595 all 0, every free pin a floating input
	for( const FreePin &p : free_pins )
		gpio_set_mode(p.port, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, p.bit);
	measure(0, settle_ms, base);
	console_printf("VDDA %lu mV, reference: 595 all 0, free pins floating\r\n",
		(unsigned long)adc_vdda_mv());
	print_header();
	print_row("ref", base, nullptr);

	uint32_t mv[ADC_PINS];
	char label[16];
	for( const FreePin &p : free_pins ) {
		bool up, down;
		pin_idle(p, up, down);
		// Drive against what holds it; free pins are driven high
		bool level = up == down ? !up : true;
		console_printf("%s: %s, driving %s\r\n", p.name,
			up == down ? (up ? "held high" : "held low") : "free",
			level ? "high" : "low");

		if( level )
			gpio_set(p.port, p.bit);
		else
			gpio_clear(p.port, p.bit);
		gpio_set_mode(p.port, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, p.bit);

		int changed = 0;
		measure(0, settle_ms, mv);
		if( rows_differ(mv, base) ) {
			format(label, sizeof(label), "%s", p.name);
			print_row(label, mv, base);
			++changed;
		}
		for( int n = 0; n < SHIFTREG_BITS; ++n ) {
			measure(1u << n, settle_ms, mv);
			if( !rows_differ(mv, base) )
				continue;
			format(label, sizeof(label), "%s+Q%d", p.name, n);
			print_row(label, mv, base);
			++changed;
		}
		if( changed )
			log_printf("scan gpio: %s %s changes %d rows", p.name, level ? "high" : "low", changed);

		shiftreg_write(0);
		gpio_set_mode(p.port, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, p.bit);
	}

	log_printf("scan gpio: done");
}
