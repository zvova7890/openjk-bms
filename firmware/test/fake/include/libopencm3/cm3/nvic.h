#ifndef FAKE_NVIC_H
#define FAKE_NVIC_H
#include <stdint.h>
#define NVIC_EXTI0_IRQ 6
#define NVIC_EXTI3_IRQ 9
inline void nvic_set_priority(uint8_t, uint8_t) {}
inline void nvic_enable_irq(uint8_t) {}
inline void nvic_disable_irq(uint8_t) {}
inline void nvic_clear_pending_irq(uint8_t) {}
#endif
