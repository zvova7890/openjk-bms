/*
 * Buzzer pin finder. probe_pin (written by gdb from buzzer-probe.py) selects
 * one pin: port * 16 + pin, 0xff = none. The selected pin plays a tone,
 * 200 ms on / 200 ms off, every other pin stays a floating input like after
 * reset. Runs from HSI, so it doesn't depend on the crystal.
 */

#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/cm3/dwt.h>

#define PIN_NONE 0xff

extern "C" {
volatile uint32_t probe_pin = PIN_NONE;
volatile uint32_t probe_hz = 2700;
}

static const uint32_t ports[] = { GPIOA, GPIOB, GPIOC };


static bool pin_valid(uint32_t p)
{
	uint32_t port = p / 16, pin = p % 16;

	if( port > 2 )
		return false;
	// SWD
	if( port == 0 && (pin == 13 || pin == 14) )
		return false;
	// 48-pin package: only PC13..15
	if( port == 2 && pin < 13 )
		return false;
	return true;
}


static void delay_cycles(uint32_t cycles)
{
	uint32_t start = dwt_read_cycle_counter();
	while( dwt_read_cycle_counter() - start < cycles );
}


int main()
{
	rcc_clock_setup_pll(&rcc_hsi_configs[RCC_CLOCK_HSI_64MHZ]);

	rcc_periph_clock_enable(RCC_GPIOA);
	rcc_periph_clock_enable(RCC_GPIOB);
	rcc_periph_clock_enable(RCC_GPIOC);
	rcc_periph_clock_enable(RCC_AFIO);

	// JTAG off, SWD stays: PA15, PB3, PB4 become plain GPIO
	gpio_primary_remap(AFIO_MAPR_SWJ_CFG_JTAG_OFF_SW_ON, 0);

	dwt_enable_cycle_counter();

	uint32_t cur = PIN_NONE;

	for( ;; ) {
		uint32_t want = probe_pin;
		if( !pin_valid(want) )
			want = PIN_NONE;

		if( want != cur ) {
			if( cur != PIN_NONE )
				gpio_set_mode(ports[cur / 16], GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, 1 << (cur % 16));
			cur = want;
			if( cur != PIN_NONE ) {
				gpio_clear(ports[cur / 16], 1 << (cur % 16));
				gpio_set_mode(ports[cur / 16], GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, 1 << (cur % 16));
			}
		}

		if( cur == PIN_NONE )
			continue;

		uint32_t port = ports[cur / 16];
		uint16_t pin = 1 << (cur % 16);
		uint32_t hz = probe_hz;
		if( hz < 100 || hz > 10000 )
			hz = 2700;

		// 200 ms tone
		uint32_t half = rcc_ahb_frequency / (2 * hz);
		for( uint32_t i = 0; i < hz / 5 * 2; ++i ) {
			gpio_toggle(port, pin);
			delay_cycles(half);
		}

		// 200 ms silence, pin low
		gpio_clear(port, pin);
		delay_cycles(rcc_ahb_frequency / 5);
	}
}
