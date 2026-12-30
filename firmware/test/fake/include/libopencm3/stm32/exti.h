#ifndef FAKE_EXTI_H
#define FAKE_EXTI_H
#include <stdint.h>
#define EXTI0 (1u << 0)
#define EXTI3 (1u << 3)
enum exti_trigger_type { EXTI_TRIGGER_RISING, EXTI_TRIGGER_FALLING, EXTI_TRIGGER_BOTH };
inline void exti_select_source(uint32_t, uint32_t) {}
inline void exti_set_trigger(uint32_t, enum exti_trigger_type) {}
inline void exti_enable_request(uint32_t) {}
inline void exti_disable_request(uint32_t) {}
inline void exti_reset_request(uint32_t) {}
#endif
