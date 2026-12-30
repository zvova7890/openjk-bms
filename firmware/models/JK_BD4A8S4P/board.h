#ifndef BOARD_H
#define BOARD_H

/*
 * JK BMS (JK_BD4A8S4P) with a replacement STM32F103C8T6 (128K flash).
 * 16 MHz crystal, PLL -> 72 MHz.
 */

#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>


/* Passive buzzer: PA15 = TIM2_CH1 with partial remap 1 (see buzzer.cpp).
 * Found with tools/buzzer-probe. */
#define BUZZER_PORT GPIOA
#define BUZZER_PIN  GPIO15

/* Three chained 74HC595 (see shiftreg.h), pins found with a multimeter.
 * Not SPI2: its MOSI would be PB15, which is OE here. */
#define SR_PORT  GPIOB
#define SR_SER   GPIO12		/* data, pin 14 of the first chip */
#define SR_RCLK  GPIO13		/* latch, pin 12 */
#define SR_SRCLK GPIO14		/* shift clock, pin 11 */
#define SR_OE    GPIO15		/* output enable, active low, pin 13 */

/* 595 outputs the firmware keeps on all the time (shiftreg.h):
 * - power hold (chip 0 Q0): the button powers the board for a moment, this
 *   keeps it on. Outputs disabled or this bit 0 = power off
 * - BK3432 Bluetooth module power (chip 0 Q4) */
#define SR_POWER_HOLD (1u << 0)
#define SR_BT_POWER   (1u << 4)

/* Switched as keep bits while on (mosfet.h): precharge MOSFET (chip 0 Q1),
 * heater (chip 0 Q2, with PC15). The balancer converter onto the selected
 * taps (chip 1 Q0, balance.cpp) */
#define SR_PRECHARGE  (1u << 1)
#define SR_HEATER     (1u << 2)
#define SR_BALANCE    (1u << 8)

/* Cells: 8 balance taps (the "8S"). 595 bits (shiftreg numbering):
 * 11 + n = tap n (cell n between taps n and n + 1), 6 / 7 = polarity for
 * odd / even cells, 9 = precheck mode, 10 = measure mode (cells.h) */
#define BOARD_CELLS  8
#define SR_POL_ODD   (1u << 6)
#define SR_POL_EVEN  (1u << 7)
#define SR_PRECHECK  (1u << 9)
#define SR_MEASURE   (1u << 10)
#define SR_TAP(n)    (1u << (11 + (n)))

/* Power button: PA1 gets the supply through a divider while pressed
 * (2.35 V at 25 V), ~0 released. Read with the ADC, the level follows
 * the supply. PB1 reads 0 while the power rail is on. */
#define BUTTON_ADC_CHANNEL 1
#define BUTTON_PRESSED_MV  600

/* The smallest pack current the board reads, mA: under it the aux chip's
 * current reads 0 (its first count starts at ~153 mA, aux.h). Smart sleep
 * counts down only under it (protect.cpp; the original: 500 mA) */
#define BOARD_CURRENT_MIN_MA 160

/* Current: its drift per kelvin of the MOS sensor and the temperature it
 * reads right at (JK_B1A8S10P/board.h, aux.cpp). Not measured on this
 * board: none */
#define BOARD_CURRENT_TEMPCO_PPM   0
#define BOARD_CURRENT_TEMPCO_REF_C 25

/* Cell readings' noise, mV (balance_pick.h): ~3 on this board too.
 * Balancing stops no lower, and the piece adaptation judges no gap under
 * it */
#define BOARD_CELL_NOISE_MV 3

/* The log's history (log.cpp), less than the default 4096: with 20 KB of
 * RAM the main stack gets what static data leaves: ~2900 bytes, start-up
 * takes ~300 of it (measured in QEMU) */
#define BOARD_LOG_RING 3584


#endif
