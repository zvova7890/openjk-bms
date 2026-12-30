#ifndef ADC_H
#define ADC_H

#include <stdint.h>

/*
 * ADC1 on every free ADC pin, for finding the cell measurement circuit.
 * PA2/PA3 are left out, they're the Bluetooth UART.
 * Values in mV, scaled with VDDA measured through the internal reference.
 */

#define ADC_PINS 8

struct AdcPin
{
	const char *name;
	uint8_t channel;
};

extern const AdcPin adc_pins[ADC_PINS];

void adc_init();

/* At most this many conversions in one read */
#define ADC_MAX_SAMPLES 64
/* Average of samples conversions, raw 0..4095. Task context, task safe.
 * The conversions run by DMA: the task waits blocked (adc.cpp) */
uint32_t adc_read_raw(uint8_t channel, int samples = 16);
/* n conversions back to back, raw, into buf (n <= ADC_MAX_SAMPLES).
 * false when the DMA never finished (buf zeroed). Task safe */
bool adc_read_samples(uint8_t channel, uint16_t *buf, int n);
/* Reads whose DMA never finished, since reset */
uint32_t adc_dma_timeouts();

/* VDDA in mV from the internal 1.20 V reference (typical, ±0.04 V) */
uint32_t adc_vdda_mv();

/* All of adc_pins at once, mV */
void adc_read_all_mv(uint32_t *mv);

/* One channel, mV */
uint32_t adc_read_mv(uint8_t channel, int samples = 16);

#endif
