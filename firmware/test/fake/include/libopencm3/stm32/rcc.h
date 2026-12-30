#ifndef FAKE_RCC_H
#define FAKE_RCC_H
#include <stdint.h>
enum rcc_periph_clken { RCC_GPIOA, RCC_GPIOB, RCC_GPIOC, RCC_AFIO };
extern uint32_t rcc_ahb_frequency;
inline void rcc_periph_clock_enable(enum rcc_periph_clken) {}
#endif
