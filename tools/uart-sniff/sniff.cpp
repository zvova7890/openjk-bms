/*
 * Pin activity sniffer, to find the BK3432 UART. Every pin stays a floating
 * input like after reset, nothing is driven. A tight loop samples
 * GPIOA/B/C and per pin counts edges and keeps the shortest pulse in CPU
 * cycles: for a UART that's one bit time, so it gives the baud rate.
 * uart-sniff.py resets and reads the counters over gdb.
 * Runs from HSI at 64 MHz, no interrupts.
 */

#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/cm3/dwt.h>

#define NPINS 48

extern "C" {
volatile uint32_t sniff_reset = 1;
volatile uint32_t sniff_cpu_hz;
volatile uint32_t sniff_loops;
volatile uint32_t edges[NPINS];
volatile uint32_t min_pulse[NPINS];
volatile uint32_t levels[3];
}

static uint32_t last_edge[NPINS];

// SWD pins PA13/PA14 toggle while gdb talks, PC0..12 don't exist on 48 pins
static const uint32_t masks[3] = { 0xffff & ~((1 << 13) | (1 << 14)), 0xffff, 0xe000 };


static inline void read_pins(uint32_t *v)
{
	v[0] = GPIO_IDR(GPIOA) & masks[0];
	v[1] = GPIO_IDR(GPIOB) & masks[1];
	v[2] = GPIO_IDR(GPIOC) & masks[2];
}


int main()
{
	rcc_clock_setup_pll(&rcc_hsi_configs[RCC_CLOCK_HSI_64MHZ]);
	sniff_cpu_hz = rcc_ahb_frequency;

	rcc_periph_clock_enable(RCC_GPIOA);
	rcc_periph_clock_enable(RCC_GPIOB);
	rcc_periph_clock_enable(RCC_GPIOC);
	rcc_periph_clock_enable(RCC_AFIO);

	// JTAG off (SWD stays): PA15/PB3/PB4 lose their JTAG pull-ups
	gpio_primary_remap(AFIO_MAPR_SWJ_CFG_JTAG_OFF_SW_ON, 0);
	gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, masks[0]);
	gpio_set_mode(GPIOB, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, masks[1]);
	gpio_set_mode(GPIOC, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, masks[2]);

	dwt_enable_cycle_counter();

	uint32_t prev[3], cur[3];
	read_pins(prev);

	for( ;; ) {
		if( sniff_reset ) {
			for( int i = 0; i < NPINS; ++i ) {
				edges[i] = 0;
				min_pulse[i] = 0xffffffff;
			}
			sniff_loops = 0;
			sniff_reset = 0;
			read_pins(prev);
		}

		read_pins(cur);
		uint32_t now = DWT_CYCCNT;
		++sniff_loops;

		for( int p = 0; p < 3; ++p ) {
			uint32_t changed = cur[p] ^ prev[p];
			while( changed ) {
				int bit = __builtin_ctz(changed);
				changed &= changed - 1;

				int i = p * 16 + bit;
				// The first edge only starts the timing
				if( edges[i]++ ) {
					uint32_t d = now - last_edge[i];
					if( d < min_pulse[i] )
						min_pulse[i] = d;
				}
				last_edge[i] = now;
			}
			prev[p] = cur[p];
			levels[p] = cur[p];
		}
	}
}
