#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>

#include <FreeRTOS.h>
#include <task.h>

#include "board.h"
#include "shiftreg.h"

static uint32_t value;
static uint32_t keep;
static bool enabled;


/* Each SER / SRCLK / RCLK level held at least this long. The 74HC595's
 * minimum pulse width is 75 ns at 2 V, 15 ns at 4.5 V: some 30..50 ns at
 * 3.3 V. And the pins are in 2 MHz mode (slow edges, tens of ns) */
#define SETTLE_NS 100
#define SETTLE_PER_S (1000000000u / SETTLE_NS)

/* SETTLE_NS at the clock now (8 MHz at start, before main() sets up the
 * PLL; rcc_ahb_frequency follows it), rounded up. A loop pass takes at
 * least one cycle, so never shorter, at any clock */
static inline void settle()
{
	uint32_t n = (rcc_ahb_frequency + SETTLE_PER_S - 1) / SETTLE_PER_S;
	for (uint32_t i = 0; i < n; ++i)
		__asm__ volatile("nop");
}


static void shift_and_latch(uint32_t v)
{
	// Highest bit first: it travels to the last chip, bit 0 ends at chip 0 Q0
	for( int i = SHIFTREG_BITS - 1; i >= 0; --i ) {
		if( v & (1u << i) )
			gpio_set(SR_PORT, SR_SER);
		else
			gpio_clear(SR_PORT, SR_SER);
		settle();
		gpio_set(SR_PORT, SR_SRCLK);
		settle();
		gpio_clear(SR_PORT, SR_SRCLK);
	}
	settle();
	gpio_set(SR_PORT, SR_RCLK);
	settle();
	gpio_clear(SR_PORT, SR_RCLK);
}


void shiftreg_init()
{
	rcc_periph_clock_enable(RCC_GPIOB);

	// OE high before it becomes an output, so the outputs never glitch on
	gpio_set(SR_PORT, SR_OE);
	gpio_clear(SR_PORT, SR_SER | SR_SRCLK | SR_RCLK);
	gpio_set_mode(SR_PORT, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL,
		SR_OE | SR_SER | SR_SRCLK | SR_RCLK);

	keep = SR_POWER_HOLD | SR_BT_POWER;
	value = keep;
	shift_and_latch(value);

	// Latch the power on: the button only powers the board while pressed
	shiftreg_enable(true);
}


/* Measuring build (Makefile): outputs that switch power never go on,
 * whoever asks (mosfet.cpp also refuses); without the balancer, its bit */
#if NOSWITCH
#define SWITCH_BITS (SR_BALANCE | SR_PRECHARGE | SR_HEATER)
#elif NOBALANCE
#define SWITCH_BITS SR_BALANCE
#else
#define SWITCH_BITS 0u
#endif


void shiftreg_write(uint32_t v)
{
	v = (v | keep) & ((1u << SHIFTREG_BITS) - 1) & ~SWITCH_BITS;

	taskENTER_CRITICAL();
	shift_and_latch(v);
	value = v;
	taskEXIT_CRITICAL();
}


uint32_t shiftreg_value()
{
	return value;
}


void shiftreg_set_keep(uint32_t bits)
{
	// Old keep bits that aren't in the new set go off. One critical section:
	// no other write gets between, and the other bits latch unchanged, so
	// a measurement in progress isn't disturbed (no hw_lock needed)
	taskENTER_CRITICAL();
	uint32_t v = value & ~keep;
	keep = bits & ((1u << SHIFTREG_BITS) - 1) & ~SWITCH_BITS;
	v = (v | keep) & ((1u << SHIFTREG_BITS) - 1);
	shift_and_latch(v);
	value = v;
	taskEXIT_CRITICAL();
}


uint32_t shiftreg_keep()
{
	return keep;
}


void shiftreg_enable(bool on)
{
	if( on )
		gpio_clear(SR_PORT, SR_OE);
	else
		gpio_set(SR_PORT, SR_OE);
	enabled = on;
}


bool shiftreg_enabled()
{
	return enabled;
}
