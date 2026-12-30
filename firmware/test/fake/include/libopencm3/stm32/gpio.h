#ifndef FAKE_GPIO_H
#define FAKE_GPIO_H
#include <stdint.h>
/* Ports index sim::gpio[] (test/sim.h); pins as in libopencm3 */
#define GPIOA 0u
#define GPIOB 1u
#define GPIOC 2u
#define GPIOD 3u
#define GPIO0  (1u << 0)
#define GPIO1  (1u << 1)
#define GPIO2  (1u << 2)
#define GPIO3  (1u << 3)
#define GPIO4  (1u << 4)
#define GPIO5  (1u << 5)
#define GPIO6  (1u << 6)
#define GPIO7  (1u << 7)
#define GPIO8  (1u << 8)
#define GPIO9  (1u << 9)
#define GPIO10 (1u << 10)
#define GPIO11 (1u << 11)
#define GPIO12 (1u << 12)
#define GPIO13 (1u << 13)
#define GPIO14 (1u << 14)
#define GPIO15 (1u << 15)
uint16_t gpio_get(uint32_t port, uint16_t pins);
void gpio_set(uint32_t port, uint16_t pins);
void gpio_clear(uint32_t port, uint16_t pins);
#endif
