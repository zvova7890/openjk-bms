#include <string.h>

#include <libopencm3/cm3/nvic.h>
#include <libopencm3/stm32/adc.h>
#include <libopencm3/stm32/dma.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>

#include <FreeRTOS.h>
#include <semphr.h>
#include <task.h>

#include "adc.h"

#define VREFINT_MV 1200

// The button task and the console both read
static SemaphoreHandle_t lock;

/*
 * Conversions by DMA, as the original: the ADC converts back to back
 * (continuous mode, 21 us each at 239.5 cycles), DMA1 channel 1 moves
 * them to dma_buf, its transfer-complete interrupt stops the ADC and
 * wakes the task, which meanwhile is blocked: the CPU sleeps or runs
 * other tasks instead of polling EOC.
 *
 * One more conversion than asked, the first dropped: it may be one of
 * the previous channel still running when the DMA starts (the interrupt
 * stops continuous mode, not the conversion under way), and it settles
 * the sampling capacitor from the previous channel's level.
 *
 * CR2: rewriting ADON = 1 starts a conversion unless another bit changes
 * in the same write. So CONT and DMA go on in one write, the start is the
 * ADON write after it, and the interrupt clears both in one write.
 */
#define IRQ_PRIORITY (6 << 4)	/* under configMAX_SYSCALL_INTERRUPT_PRIORITY */
#define DMA_TIMEOUT_MS 20	/* 65 conversions take 1.4 ms */

static uint16_t dma_buf[ADC_MAX_SAMPLES + 1];
static volatile TaskHandle_t waiter;	// null before the scheduler: polled
static volatile bool dma_done;
static volatile uint32_t dma_timeouts;

void dma1_channel1_isr()
{
	dma_clear_interrupt_flags(DMA1, DMA_CHANNEL1, DMA_TCIF | DMA_GIF);
	ADC_CR2(ADC1) &= ~(ADC_CR2_CONT | ADC_CR2_DMA);	// no new conversion
	dma_disable_channel(DMA1, DMA_CHANNEL1);
	dma_done = true;
	TaskHandle_t t = waiter;
	if (t) {
		BaseType_t woken = pdFALSE;
		vTaskNotifyGiveFromISR(t, &woken);
		portYIELD_FROM_ISR(woken);
	}
}


/* n conversions of channel into dma_buf[1..n]; the caller holds the lock
 * (when the scheduler runs). false: no transfer-complete (dma_buf zeroed) */
static bool convert(uint8_t channel, int n, bool running)
{
	uint8_t seq[1] = { channel };
	adc_set_regular_sequence(ADC1, 1, seq);
	(void)ADC_DR(ADC1);			// a stale EOC would be taken at once

	dma_disable_channel(DMA1, DMA_CHANNEL1);
	dma_set_number_of_data(DMA1, DMA_CHANNEL1, n + 1);
	dma_done = false;
	waiter = running ? xTaskGetCurrentTaskHandle() : nullptr;
	if (running)
		ulTaskNotifyTake(pdTRUE, 0);	// a stale notification
	dma_enable_channel(DMA1, DMA_CHANNEL1);

	ADC_CR2(ADC1) |= ADC_CR2_CONT | ADC_CR2_DMA;	// changes bits: no start
	ADC_CR2(ADC1) |= ADC_CR2_ADON;			// the start

	bool ok;
	if (running) {
		ok = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(DMA_TIMEOUT_MS)) != 0;
	} else {
		uint32_t spins = 0;
		while (!dma_done && ++spins < 2000000);
		ok = dma_done;
	}
	waiter = nullptr;
	if (!ok) {
		ADC_CR2(ADC1) &= ~(ADC_CR2_CONT | ADC_CR2_DMA);
		dma_disable_channel(DMA1, DMA_CHANNEL1);
		memset(dma_buf, 0, sizeof dma_buf);
		++dma_timeouts;
	}
	return ok;
}

const AdcPin adc_pins[ADC_PINS] = {
	{ "PA0", 0 }, { "PA1", 1 }, { "PA4", 4 }, { "PA5", 5 },
	{ "PA6", 6 }, { "PA7", 7 }, { "PB0", 8 }, { "PB1", 9 },
};


void adc_init()
{
	rcc_periph_clock_enable(RCC_GPIOA);
	rcc_periph_clock_enable(RCC_GPIOB);
	rcc_periph_clock_enable(RCC_ADC1);
	lock = xSemaphoreCreateMutex();

	// Analog mode only cuts the digital input, the pins stay high impedance
	gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_ANALOG,
		GPIO0 | GPIO1 | GPIO4 | GPIO5 | GPIO6 | GPIO7);
	gpio_set_mode(GPIOB, GPIO_MODE_INPUT, GPIO_CNF_INPUT_ANALOG, GPIO0 | GPIO1);

	// ADC clock: APB2 72 MHz / 6 = 12 MHz, set by the clock setup
	adc_power_off(ADC1);
	rcc_periph_reset_pulse(RST_ADC1);
	adc_disable_scan_mode(ADC1);
	adc_set_single_conversion_mode(ADC1);
	adc_disable_external_trigger_regular(ADC1);
	adc_set_right_aligned(ADC1);
	// Longest sample time: the sources may be high impedance dividers
	adc_set_sample_time_on_all_channels(ADC1, ADC_SMPR_SMP_239DOT5CYC);
	adc_enable_temperature_sensor();	// also turns on VREFINT

	adc_power_on(ADC1);
	// tSTAB 1 us, then at least 2 ADC clocks before calibrating
	for( volatile int i = 0; i < 1000; ++i );
	adc_reset_calibration(ADC1);
	adc_calibrate(ADC1);

	// DMA1 channel 1: ADC1's data register into dma_buf, 16 bit
	rcc_periph_clock_enable(RCC_DMA1);
	dma_channel_reset(DMA1, DMA_CHANNEL1);
	dma_set_peripheral_address(DMA1, DMA_CHANNEL1, (uint32_t)&ADC_DR(ADC1));
	dma_set_memory_address(DMA1, DMA_CHANNEL1, (uint32_t)dma_buf);
	dma_set_read_from_peripheral(DMA1, DMA_CHANNEL1);
	dma_enable_memory_increment_mode(DMA1, DMA_CHANNEL1);
	dma_set_peripheral_size(DMA1, DMA_CHANNEL1, DMA_CCR_PSIZE_16BIT);
	dma_set_memory_size(DMA1, DMA_CHANNEL1, DMA_CCR_MSIZE_16BIT);
	dma_set_priority(DMA1, DMA_CHANNEL1, DMA_CCR_PL_MEDIUM);
	dma_enable_transfer_complete_interrupt(DMA1, DMA_CHANNEL1);
	nvic_set_priority(NVIC_DMA1_CHANNEL1_IRQ, IRQ_PRIORITY);
	nvic_enable_irq(NVIC_DMA1_CHANNEL1_IRQ);
}


static int clamp_samples(int n)
{
	return n < 1 ? 1 : n > ADC_MAX_SAMPLES ? ADC_MAX_SAMPLES : n;
}


uint32_t adc_read_raw(uint8_t channel, int samples)
{
	samples = clamp_samples(samples);
	bool running = xTaskGetSchedulerState() == taskSCHEDULER_RUNNING;
	if (running)
		xSemaphoreTake(lock, portMAX_DELAY);

	convert(channel, samples, running);
	uint32_t sum = 0;
	for( int i = 1; i <= samples; ++i )
		sum += dma_buf[i];

	if (running)
		xSemaphoreGive(lock);
	return (sum + samples / 2) / samples;
}


bool adc_read_samples(uint8_t channel, uint16_t *buf, int n)
{
	n = clamp_samples(n);
	bool running = xTaskGetSchedulerState() == taskSCHEDULER_RUNNING;
	if (running)
		xSemaphoreTake(lock, portMAX_DELAY);

	bool ok = convert(channel, n, running);
	memcpy(buf, dma_buf + 1, n * sizeof *buf);

	if (running)
		xSemaphoreGive(lock);
	return ok;
}


uint32_t adc_dma_timeouts()
{
	return dma_timeouts;
}


/* Measured again at most once a second (it follows the temperature only):
 * every adc_read_mv() measuring it took 32 conversions, the button's poll
 * every 20 ms 3.7 % of the CPU */
#define VDDA_MS 1000

uint32_t adc_vdda_mv()
{
	static volatile uint32_t mv;
	static volatile TickType_t at;
	bool running = xTaskGetSchedulerState() == taskSCHEDULER_RUNNING;
	TickType_t now = running ? xTaskGetTickCount() : 0;
	if (mv && running && now - at < pdMS_TO_TICKS(VDDA_MS))
		return mv;
	uint32_t raw = adc_read_raw(ADC_CHANNEL_VREF, 32);
	uint32_t v = raw ? VREFINT_MV * 4095 / raw : 0;
	at = now;
	mv = v;
	return v;
}


void adc_read_all_mv(uint32_t *mv)
{
	uint32_t vdda = adc_vdda_mv();
	for( int i = 0; i < ADC_PINS; ++i )
		mv[i] = adc_read_raw(adc_pins[i].channel) * vdda / 4095;
}


uint32_t adc_read_mv(uint8_t channel, int samples)
{
	return adc_read_raw(channel, samples) * adc_vdda_mv() / 4095;
}
