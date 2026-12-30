#include <string.h>

#include <FreeRTOS.h>
#include <task.h>

#include <libopencm3/cm3/nvic.h>
#include <libopencm3/stm32/exti.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/timer.h>

#include "aux.h"
#include "board.h"
#include "calib.h"
#include "console.h"
#include "log.h"

#define AUX_PORT GPIOB
#define AUX_RX   GPIO2
#define BAUD     2400

/* TIM4 counts at 1 MHz: a bit is 417 us */
#define TIMER_HZ  1000000
#define BIT_US    (TIMER_HZ / BAUD)
#define FIRST_US  (BIT_US + BIT_US / 2)	// start edge to the middle of bit 0

/* No FreeRTOS calls in these ISRs: above configMAX_SYSCALL_INTERRUPT_PRIORITY
 * (5), so critical sections don't shift the sampling */
#define IRQ_PRIORITY (3 << 4)	// over the comparators' (protect.cpp): they busy-wait

#define FRAME_LEN 32
#define RING      64	// 2400 baud = 240 bytes/s, drained every 50 ms

/* ISR -> task byte ring, single producer and consumer */
static volatile uint8_t ring[RING];
static volatile uint32_t ring_head, ring_tail;

/* Receiver state, ISR only */
static volatile int rx_bit;	// 0..7 data, 8 stop
static volatile uint8_t rx_byte;

/* Counters */
static volatile uint32_t rx_bytes, rx_framing, rx_overflow;
static uint32_t good_frames, bad_frames;

/* Latest frame and temperatures, task -> readers under a critical section */
static uint8_t last_frame[FRAME_LEN];
static int16_t temps[AUX_NTC];
static AuxCurrent current;
static TickType_t last_tick;
static bool have_frame;
static uint32_t frame_seq;


static inline bool rx()
{
	return gpio_get(AUX_PORT, AUX_RX);
}


/* Start bit: wait for the middle of bit 0 */
void exti2_isr()
{
	exti_reset_request(EXTI2);
	exti_disable_request(EXTI2);
	rx_bit = 0;
	rx_byte = 0;
	timer_set_period(TIM4, FIRST_US - 1);
	timer_set_counter(TIM4, 0);
	timer_clear_flag(TIM4, TIM_SR_UIF);
	timer_enable_counter(TIM4);
}


void tim4_isr()
{
	timer_clear_flag(TIM4, TIM_SR_UIF);
	bool level = rx();

	if( rx_bit == 0 )
		timer_set_period(TIM4, BIT_US - 1);	// no preload: from now on

	if( rx_bit < 8 ) {
		if( level )
			rx_byte |= 1 << rx_bit;
		++rx_bit;
		return;
	}

	// Stop bit
	timer_disable_counter(TIM4);
	if( level ) {
		uint32_t next = (ring_head + 1) % RING;
		if( next != ring_tail ) {
			ring[ring_head] = rx_byte;
			ring_head = next;
			++rx_bytes;
		} else {
			++rx_overflow;
		}
	} else {
		++rx_framing;	// resyncs on the next falling edge
	}
	exti_reset_request(EXTI2);
	exti_enable_request(EXTI2);
}


/* ln(x), x > 0, no libm: x = m * 2^e, m in [1, 2), then atanh series */
static float ln(float x)
{
	int e = 0;
	while( x >= 2.0f ) { x *= 0.5f; ++e; }
	while( x < 1.0f ) { x *= 2.0f; --e; }
	float z = (x - 1.0f) / (x + 1.0f), z2 = z * z;
	float s = z * (1.0f + z2 * (1.0f / 3 + z2 * (1.0f / 5 + z2 * (1.0f / 7 + z2 / 9))));
	return 2.0f * s + e * 0.69314718f;
}


/* As the original: B 3950, 10k at 25 C, tenths of a degree. Under 200 ohm
 * (shorted) or over 900k (open, -1 not fitted): none (FUN_08014122) */
static int16_t ntc_decidegrees(int32_t ohm)
{
	if (ohm < 200 || ohm > 900000)
		return AUX_NO_SENSOR;
	float k = 1.0f / (ln(ohm / 10000.0f) / 3950.0f + 0.0033500837520938f);
	float c = k - 273.5f;
	return (int16_t)(c * 10.0f + (c < 0 ? -0.5f : 0.5f));
}


static int32_t i32(const uint8_t *p)
{
	return (int32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24);
}


static uint16_t u16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}


/* As the original's FUN_08014248, times the calibration factor, but this
 * board's scale (aux_counts_ma: 77.5 mA a count + 131; BD6A: 40
 * charge, 80 discharge, no offset). Discharge assumed the same
 */
uint32_t aux_counts_ma(uint32_t raw)
{
	if (raw == 0)
		return 0;
	if (raw == 1)
		return AUX_MA_ONE_COUNT;
	return (raw * 775 + 1310 + 5) / 10;
}


static bool watch;
static uint16_t watch_chg = 0xffff, watch_dsg = 0xffff;

#ifndef BOARD_CURRENT_TEMPCO_PPM
#define BOARD_CURRENT_TEMPCO_PPM   0
#define BOARD_CURRENT_TEMPCO_REF_C 25
#endif
static volatile int32_t tempco_ppm = BOARD_CURRENT_TEMPCO_PPM;
static volatile int16_t tempco_ref_dc = BOARD_CURRENT_TEMPCO_REF_C * 10;

void aux_tempco(int32_t &ppm, int16_t &ref_dc)
{
	taskENTER_CRITICAL();
	ppm = tempco_ppm;
	ref_dc = tempco_ref_dc;
	taskEXIT_CRITICAL();
}

void aux_tempco_set(int32_t ppm, int16_t ref_dc)
{
	taskENTER_CRITICAL();
	tempco_ppm = ppm;
	tempco_ref_dc = ref_dc;
	taskEXIT_CRITICAL();
}


/* mos_dc: the MOS sensor in the same frame, for the drift */
static AuxCurrent decode_current(const uint8_t *f, int16_t mos_dc)
{
	AuxCurrent c;
	c.charge_raw = u16(f + 2);
	c.discharge_raw = u16(f + 4);
	c.word6 = (int16_t)u16(f + 6);
	c.byte28 = f[28];

	uint32_t chg = c.charge_raw;
	uint32_t dsg = c.discharge_raw;
	if( dsg < chg )
		c.ma = (int32_t)calib_counts_ma(true, chg);
	else
		c.ma = -(int32_t)calib_counts_ma(false, dsg);
	// The reading grows with the shunts' temperature: back to the
	// reference one. ppm/K times 0.1 K: / 10^7
	int32_t k = tempco_ppm;
	if (k && c.ma && mos_dc != AUX_NO_SENSOR)
		c.ma = (int32_t)((int64_t)c.ma * (10000000 - (int64_t)k * (mos_dc - tempco_ref_dc)) / 10000000);
	return c;
}


static void frame_done(const uint8_t *f)
{
	uint8_t sum = 0;
	for( int k = 0; k < FRAME_LEN - 1; ++k )
		sum += f[k];
	if( f[30] != 0x03 || sum != f[FRAME_LEN - 1] ) {
		++bad_frames;
		return;
	}
	++good_frames;

	int16_t t[AUX_NTC];
	for( int k = 0; k < AUX_NTC; ++k )
		t[k] = ntc_decidegrees(i32(f + 8 + 4 * k));
	AuxCurrent c = decode_current(f, t[AUX_NTC_MOS]);
	if( watch && (c.charge_raw != watch_chg || c.discharge_raw != watch_dsg) ) {
		watch_chg = c.charge_raw;
		watch_dsg = c.discharge_raw;
		log_printf("aux: charge %u discharge %u counts, %ld mA", c.charge_raw,
			c.discharge_raw, (long)c.ma);
	}

	taskENTER_CRITICAL();
	memcpy(last_frame, f, FRAME_LEN);
	memcpy(temps, t, sizeof temps);
	current = c;
	last_tick = xTaskGetTickCount();
	have_frame = true;
	++frame_seq;
	taskEXIT_CRITICAL();
}


static void aux_task(void *)
{
	static uint8_t frame[FRAME_LEN];
	int len = 0;

	for( ;; ) {
		vTaskDelay(pdMS_TO_TICKS(50));
		while( ring_tail != ring_head ) {
			uint8_t b = ring[ring_tail];
			ring_tail = (ring_tail + 1) % RING;

			// Sync on 55 AA, then 30 more bytes
			if( len == 0 && b != 0x55 )
				continue;
			if( len == 1 && b != 0xaa ) {
				len = b == 0x55 ? 1 : 0;
				continue;
			}
			frame[len++] = b;
			if( len == FRAME_LEN ) {
				frame_done(frame);
				len = 0;
			}
		}
	}
}


void aux_init()
{
	rcc_periph_clock_enable(RCC_GPIOB);
	rcc_periph_clock_enable(RCC_AFIO);
	rcc_periph_clock_enable(RCC_TIM4);
	rcc_periph_reset_pulse(RST_TIM4);

	// As the original: input with pull-up
	gpio_set(AUX_PORT, AUX_RX);
	gpio_set_mode(AUX_PORT, GPIO_MODE_INPUT, GPIO_CNF_INPUT_PULL_UPDOWN, AUX_RX);

	// APB1 prescaler is 2, so the timer clock is twice APB1
	timer_set_prescaler(TIM4, rcc_apb1_frequency * 2 / TIMER_HZ - 1);
	timer_disable_preload(TIM4);
	timer_set_mode(TIM4, TIM_CR1_CKD_CK_INT, TIM_CR1_CMS_EDGE, TIM_CR1_DIR_UP);
	timer_update_on_overflow(TIM4);
	// PSC is buffered: loaded at an update event only. Without one the first
	// start bit after reset counts at 72 MHz, not 1 MHz (framing errors,
	// the first frames lost; found in QEMU, docs/qemu.md). URS: no UIF
	timer_generate_event(TIM4, TIM_EGR_UG);
	timer_enable_irq(TIM4, TIM_DIER_UIE);
	nvic_set_priority(NVIC_TIM4_IRQ, IRQ_PRIORITY);
	nvic_enable_irq(NVIC_TIM4_IRQ);

	exti_select_source(EXTI2, AUX_PORT);
	exti_set_trigger(EXTI2, EXTI_TRIGGER_FALLING);
	exti_reset_request(EXTI2);
	exti_enable_request(EXTI2);
	nvic_set_priority(NVIC_EXTI2_IRQ, IRQ_PRIORITY);
	nvic_enable_irq(NVIC_EXTI2_IRQ);

	xTaskCreate(aux_task, "aux", 160, nullptr, 1, nullptr);
}


void aux_receive(bool on)
{
	if (on) {
		exti_reset_request(EXTI2);
		exti_enable_request(EXTI2);
	} else {
		exti_disable_request(EXTI2);
		timer_disable_counter(TIM4);
	}
}


bool aux_temps(int16_t decidegrees[AUX_NTC], uint32_t *seq)
{
	taskENTER_CRITICAL();
	bool ok = have_frame && xTaskGetTickCount() - last_tick < pdMS_TO_TICKS(AUX_TIMEOUT_MS);
	memcpy(decidegrees, temps, sizeof temps);
	if (seq)
		*seq = frame_seq;
	taskEXIT_CRITICAL();
	return ok;
}


bool aux_current(AuxCurrent &c)
{
	taskENTER_CRITICAL();
	bool ok = have_frame && xTaskGetTickCount() - last_tick < pdMS_TO_TICKS(AUX_TIMEOUT_MS);
	c = current;
	taskEXIT_CRITICAL();
	return ok;
}


void aux_command(int argc, char **argv)
{
	if( argc == 3 && !strcmp(argv[1], "watch") ) {
		watch = !strcmp(argv[2], "on");
		watch_chg = watch_dsg = 0xffff;
		console_printf("aux watch %s\r\n", watch ? "on: a log line at each count change" : "off");
		return;
	}

	uint8_t f[FRAME_LEN];
	int16_t t[AUX_NTC];

	taskENTER_CRITICAL();
	bool have = have_frame;
	TickType_t age = xTaskGetTickCount() - last_tick;
	memcpy(f, last_frame, FRAME_LEN);
	memcpy(t, temps, sizeof t);
	taskEXIT_CRITICAL();

	console_printf("aux: %lu bytes, %lu framing errors, %lu overflows, %lu good frames, %lu bad\r\n",
		(unsigned long)rx_bytes, (unsigned long)rx_framing, (unsigned long)rx_overflow,
		(unsigned long)good_frames, (unsigned long)bad_frames);
	if( !have ) {
		console_printf("no good frame yet\r\n");
		return;
	}

	console_printf("last frame %lu ms ago:\r\n  ", (unsigned long)(age * portTICK_PERIOD_MS));
	for( int i = 0; i < FRAME_LEN; ++i )
		console_printf("%02x%s", f[i], i == FRAME_LEN - 1 ? "\r\n" : (i % 16 == 15 ? "\r\n  " : " "));
	AuxCurrent c = decode_current(f, t[AUX_NTC_MOS]);
	console_printf("  current %ld mA, charge raw %u, discharge raw %u, i16@6 %d, b28 %u\r\n",
		(long)c.ma, c.charge_raw, c.discharge_raw, c.word6, c.byte28);
	static const char *const name[AUX_NTC] = { "T1", "T2", "T3", "T4", "MOS" };
	for( int k = 0; k < AUX_NTC; ++k ) {
		console_printf("  %-3s %7ld ohm", name[k], (long)i32(f + 8 + 4 * k));
		if( t[k] == AUX_NO_SENSOR )
			console_printf("  --\r\n");
		else
			console_printf("  %s%d.%d C\r\n", t[k] < 0 ? "-" : "",
				(t[k] < 0 ? -t[k] : t[k]) / 10, (t[k] < 0 ? -t[k] : t[k]) % 10);
	}
}
