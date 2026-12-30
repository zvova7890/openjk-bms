#include <stdlib.h>

#include <FreeRTOS.h>
#include <task.h>
#include <semphr.h>

#include <libopencm3/cm3/dwt.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>

#include "adc.h"
#include "aux.h"
#include "board.h"
#include "calib.h"
#include "cells.h"
#include "console.h"
#include "log.h"
#include "shiftreg.h"

#define MEAS_EN_PORT GPIOA
#define MEAS_EN_PIN  GPIO11

#define ADC_CH_PRECHECK 4	/* PA4 */
#define ADC_CH_CELL     5	/* PA5 */

/* As the original: 42 samples, sorted, mean of the middle third */
#define SAMPLES 42

#define SR_POL (SR_POL_ODD | SR_POL_EVEN)


static void delay_us(uint32_t us)
{
	uint32_t start = dwt_read_cycle_counter();
	uint32_t cycles = us * (rcc_ahb_frequency / 1000000);
	while( dwt_read_cycle_counter() - start < cycles );
}


/* The 1 ms between the switching steps: at least that, asleep (1..2 ms,
 * the tick) once the scheduler runs; spinning before */
static void settle()
{
	if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING)
		vTaskDelay(2);
	else
		delay_us(1000);
}


/* The filter: v sorted, the sum of its middle third (KEPT samples), so
 * the average keeps its fraction */
#define KEPT (SAMPLES / 3)

static uint32_t middle_sum(uint16_t *v)
{
	// Insertion sort, 42 values
	for (int i = 1; i < SAMPLES; ++i) {
		uint16_t x = v[i];
		int j = i - 1;
		for (; j >= 0 && v[j] > x; --j)
			v[j + 1] = v[j];
		v[j + 1] = x;
	}

	uint32_t sum = 0;
	for (int i = KEPT; i < 2 * KEPT; ++i)
		sum += v[i];
	return sum;
}


/* One filtered read, raw * KEPT */
static uint32_t filtered_sum(uint8_t channel)
{
	static uint16_t s[SAMPLES];
	adc_read_samples(channel, s, SAMPLES);	// back to back, by DMA
	return middle_sum(s);
}


uint32_t cells_adc_filtered(uint8_t channel)
{
	return filtered_sum(channel) / KEPT;
}


static SemaphoreHandle_t hw_mutex;

void hw_lock()
{
	taskENTER_CRITICAL();
	if( !hw_mutex )
		hw_mutex = xSemaphoreCreateMutex();
	taskEXIT_CRITICAL();
	xSemaphoreTake(hw_mutex, portMAX_DELAY);
}


void hw_unlock()
{
	xSemaphoreGive(hw_mutex);
}


static bool enabled;

bool cells_enabled()
{
	return enabled;
}


bool cells_begin()
{
	if (enabled)
		return true;
	cells_enable(true);
	vTaskDelay(pdMS_TO_TICKS(10));
	return false;
}


void cells_end(bool was)
{
	if (!was)
		cells_enable(false);
}


void cells_enable(bool on)
{
	enabled = on;
	dwt_enable_cycle_counter();
	rcc_periph_clock_enable(RCC_GPIOA);
	if( on ) {
		gpio_set(MEAS_EN_PORT, MEAS_EN_PIN);
		gpio_set_mode(MEAS_EN_PORT, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, MEAS_EN_PIN);
	} else {
		gpio_clear(MEAS_EN_PORT, MEAS_EN_PIN);
		gpio_set_mode(MEAS_EN_PORT, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, MEAS_EN_PIN);
	}
}


uint32_t cell_bits(int n)
{
	return (n & 1 ? SR_POL_ODD : SR_POL_EVEN) | SR_TAP(n) | SR_TAP(n + 1);
}


void cell_select(int n, uint32_t extra)
{
	shiftreg_write((cell_bits(n) & SR_POL) | extra);
	settle();
	shiftreg_write(cell_bits(n) | extra);
}


void cell_deselect(int n)
{
	// As the original: taps off, 1 ms, polarity off
	shiftreg_write(cell_bits(n) & SR_POL);
	settle();
	shiftreg_write(0);
	settle();
}


/* The cell divider (board.h), else the 40 A board's 1.68 (15.41) */
#ifndef BOARD_CELL_DIVIDER
#define BOARD_CELL_DIVIDER 1.68f
#endif

/* As the original: raw * divider * vref / 4096, rounded to mV; but from
 * the filter's sum (raw * KEPT): the original drops the average's fraction
 * first, steps of 1.2 (40 A board) or 1.5 mV and half a step low */
static uint32_t to_cell_mv(uint32_t sum)
{
	return (uint32_t)(sum * BOARD_CELL_DIVIDER * calib_vref() / (4096.0f * KEPT) * 1000.0f + 0.5f);
}


uint32_t cell_read_raw_mv(int n)
{
	cell_select(n);
	shiftreg_write(cell_bits(n) | SR_MEASURE);
	settle();
	uint32_t mv = cell_read_selected_mv();
	cell_deselect(n);
	return mv;
}


uint32_t cell_read_selected_mv()
{
	return to_cell_mv(filtered_sum(ADC_CH_CELL));
}


/* Wire resistance per cell, uOhm (settings 34.., written by protect.cpp) */
static volatile uint32_t wire_uohm[BOARD_CELLS];

void cells_set_wire_uohm(int n, uint32_t uohm)
{
	if( n >= 0 && n < BOARD_CELLS )
		wire_uohm[n] = uohm;
}


uint32_t cell_read_mv(int n)
{
	uint32_t mv = cell_read_raw_mv(n);
	if( n < 0 || n >= BOARD_CELLS || !wire_uohm[n] )
		return mv;
	// As the original (sample_cells): mV - pack mA * uOhm / 1e6
	AuxCurrent c;
	if( !aux_current(c) )
		return mv;
	int32_t drop = (int32_t)((int64_t)c.ma * wire_uohm[n] / 1000000);
	int32_t v = (int32_t)mv - drop;
	return v > 0 ? (uint32_t)v : 0;
}


static uint32_t round_mv[BOARD_CELLS];
static int round_n;			// 0: none
static TickType_t round_at;

void cells_round_put(const uint32_t *mv, int n)
{
	round_n = n < BOARD_CELLS ? n : BOARD_CELLS;
	for (int i = 0; i < round_n; ++i)
		round_mv[i] = mv[i];
	round_at = xTaskGetTickCount();
}


bool cells_round_take(uint32_t *mv, int n)
{
	bool ok = n > 0 && round_n >= n && xTaskGetTickCount() - round_at <= pdMS_TO_TICKS(CELLS_ROUND_MS);
	if (ok) {
		for (int i = 0; i < n; ++i)
			mv[i] = round_mv[i];
	}
	round_n = 0;
	return ok;
}


void cells_round_drop()
{
	round_n = 0;
}


void cells_command(int argc, char **argv)
{
	uint32_t delay_ms = argc > 1 ? strtoul(argv[1], nullptr, 0) : 1;
	if( delay_ms > 1000 ) {
		console_printf("cells [delay_ms 0..1000]\r\n");
		return;
	}

	cells_enable(true);
	vTaskDelay(pdMS_TO_TICKS(10));

	uint32_t vref_uv = (uint32_t)(calib_vref() * 1000000.0f + 0.5f);
	console_printf("vref %lu.%06lu V (cal), read %lu ms after measure mode\r\n",
		(unsigned long)(vref_uv / 1000000), (unsigned long)(vref_uv % 1000000),
		(unsigned long)delay_ms);
	console_printf("cell  precheck PA4    PA5 raw  cell mV\r\n");

	uint32_t total = 0;
	for( int n = 0; n < BOARD_CELLS; ++n ) {
		cell_select(n);

		shiftreg_write(cell_bits(n) | SR_PRECHECK);
		delay_us(1000);
		uint32_t pre = cells_adc_filtered(ADC_CH_PRECHECK) * (vref_uv / 1000) / 4096;

		shiftreg_write(cell_bits(n) | SR_MEASURE);
		delay_us(delay_ms * 1000);
		uint32_t sum = filtered_sum(ADC_CH_CELL);
		uint32_t raw = sum / KEPT;
		uint32_t pin = raw * (vref_uv / 1000) / 4096;
		uint32_t cell = to_cell_mv(sum);

		cell_deselect(n);

		total += cell;
		console_printf("%-4d  %5lu mV       %4lu (%4lu mV)  %5lu%s\r\n", n + 1,
			(unsigned long)pre, (unsigned long)raw, (unsigned long)pin,
			(unsigned long)cell, raw >= 4090 ? "  full scale" : "");
	}
	console_printf("sum %lu mV\r\n", (unsigned long)total);

	cells_enable(false);
	log_printf("cells: sum %lu mV", (unsigned long)total);
}
