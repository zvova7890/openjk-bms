#ifndef BUZZER_H
#define BUZZER_H

#include <stdint.h>

#define BUZZER_DEFAULT_HZ 2900

void buzzer_init();

void buzzer_on(uint32_t freq_hz = BUZZER_DEFAULT_HZ);
void buzzer_off();

/* Blocks the calling task for ms, task context only */
void buzzer_beep(uint32_t ms, uint32_t freq_hz = BUZZER_DEFAULT_HZ);

#endif
