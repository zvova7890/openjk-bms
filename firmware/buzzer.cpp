#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/timer.h>

#include <FreeRTOS.h>
#include <task.h>

#include "board.h"
#include "buzzer.h"

/*
 * Passive buzzer on PA15 = TIM2_CH1 (partial remap 1). The timer makes the
 * square wave in hardware, 50% duty.
 */

/* TIM2 counts at 1 MHz */
#define TONE_TIMER_HZ 1000000


void buzzer_init()
{
	rcc_periph_clock_enable(RCC_GPIOA);
	rcc_periph_clock_enable(RCC_AFIO);
	rcc_periph_clock_enable(RCC_TIM2);
	rcc_periph_reset_pulse(RST_TIM2);

	// PA15 is JTDI after reset: JTAG off (SWD stays), TIM2_CH1 to PA15
	gpio_primary_remap(AFIO_MAPR_SWJ_CFG_JTAG_OFF_SW_ON, AFIO_MAPR_TIM2_REMAP_PARTIAL_REMAP1);

	// APB1 prescaler is 2, so the timer clock is twice APB1
	timer_set_prescaler(TIM2, rcc_apb1_frequency * 2 / TONE_TIMER_HZ - 1);
	timer_enable_preload(TIM2);
	timer_enable_oc_preload(TIM2, TIM_OC1);

	// Low while silent, a passive buzzer must not sit on DC
	timer_set_oc_mode(TIM2, TIM_OC1, TIM_OCM_FORCE_LOW);
	timer_enable_oc_output(TIM2, TIM_OC1);

	gpio_set_mode(BUZZER_PORT, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_ALTFN_PUSHPULL, BUZZER_PIN);
}


void buzzer_on(uint32_t freq_hz)
{
	if( freq_hz < 20 || freq_hz > 20000 )
		freq_hz = BUZZER_DEFAULT_HZ;

	uint32_t period = TONE_TIMER_HZ / freq_hz;

	timer_disable_counter(TIM2);
	timer_set_period(TIM2, period - 1);
	timer_set_oc_value(TIM2, TIM_OC1, period / 2);
	timer_set_counter(TIM2, 0);
	// Load ARR/CCR now instead of at the next update
	timer_generate_event(TIM2, TIM_EGR_UG);
	timer_set_oc_mode(TIM2, TIM_OC1, TIM_OCM_PWM1);
	timer_enable_counter(TIM2);
}


void buzzer_off()
{
	timer_set_oc_mode(TIM2, TIM_OC1, TIM_OCM_FORCE_LOW);
	timer_disable_counter(TIM2);
}


void buzzer_beep(uint32_t ms, uint32_t freq_hz)
{
	buzzer_on(freq_hz);
	vTaskDelay(pdMS_TO_TICKS(ms));
	buzzer_off();
}
