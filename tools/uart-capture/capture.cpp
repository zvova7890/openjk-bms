/*
 * Receive-only capture of the BK3432 -> MCU line: USART2 RX on PA3.
 * PA2 (TX) is left a floating input, nothing is sent to the BK3432.
 * Bytes go to a buffer with a cycle-counter timestamp each, uart-capture.py
 * sets the baud, resets and reads it over gdb. HSI 64 MHz, polling, no IRQs.
 */

#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/usart.h>
#include <libopencm3/cm3/dwt.h>

#define CAP_SIZE 1024

extern "C" {
volatile uint32_t cap_reset = 1;
volatile uint32_t cap_baud = 115200;
volatile uint32_t cap_cpu_hz;
volatile uint32_t cap_count;
volatile uint32_t cap_framing_errors;
volatile uint32_t cap_noise_errors;
volatile uint32_t cap_overruns;
volatile uint8_t cap_data[CAP_SIZE];
volatile uint32_t cap_time[CAP_SIZE];
}


int main()
{
	rcc_clock_setup_pll(&rcc_hsi_configs[RCC_CLOCK_HSI_64MHZ]);
	cap_cpu_hz = rcc_ahb_frequency;

	rcc_periph_clock_enable(RCC_GPIOA);
	rcc_periph_clock_enable(RCC_USART2);

	// RX only: PA3 input, PA2 stays a floating input as after reset
	gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, GPIO3);

	dwt_enable_cycle_counter();

	for( ;; ) {
		if( cap_reset ) {
			usart_disable(USART2);
			usart_set_baudrate(USART2, cap_baud);
			usart_set_databits(USART2, 8);
			usart_set_stopbits(USART2, USART_STOPBITS_1);
			usart_set_parity(USART2, USART_PARITY_NONE);
			usart_set_flow_control(USART2, USART_FLOWCONTROL_NONE);
			usart_set_mode(USART2, USART_MODE_RX);
			usart_enable(USART2);

			cap_count = 0;
			cap_framing_errors = 0;
			cap_noise_errors = 0;
			cap_overruns = 0;
			cap_reset = 0;
		}

		uint32_t sr = USART_SR(USART2);
		if( !(sr & USART_SR_RXNE) )
			continue;

		// Reading SR then DR also clears the error flags
		uint8_t b = USART_DR(USART2);
		if( sr & USART_SR_FE )
			++cap_framing_errors;
		if( sr & USART_SR_NE )
			++cap_noise_errors;
		if( sr & USART_SR_ORE )
			++cap_overruns;

		uint32_t n = cap_count;
		if( n < CAP_SIZE ) {
			cap_data[n] = b;
			cap_time[n] = DWT_CYCCNT;
			cap_count = n + 1;
		}
	}
}
