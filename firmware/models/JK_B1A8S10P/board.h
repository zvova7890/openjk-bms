#ifndef BOARD_H
#define BOARD_H

/*
 * JK BMS JK-B1A8S10P (100 A, HW V21F, stock software V21.02), MCU Geehy
 * APM32F402CBT6 (mcu/). 16 MHz crystal, PLL -> 72 MHz, as the stock
 * SystemInit (0x08017298: HSE / 2 * 9, flash latency 2, APB1 / 2).
 *
 * From the stock firmware (docs/jk-b1a8s10p.md), the same as JK_BD4A8S4P:
 * - three 74HC595: SER PB12, RCLK PB13, SRCLK PB14 (0x0800d4fc, 0x080098b8),
 *   OE PB15 active low (0x08009908), highest bit first, 24 bits
 * - 595 bit 0 power hold, bit 4 Bluetooth power (0x0800a40c, the BLE task
 *   at 0x08004144)
 * - Bluetooth on USART2 PA2 / PA3, 115200 (0x08004512), its own chip
 *   (HCG32P03 / HCG32P0B, not the BK3432)
 * - buzzer PA15 = TIM2_CH1, partial remap (0x080076c2)
 * - EEPROM 24C16 on PB6 (SCL) / PB7 (SDA), bit-banged (0x08008426)
 *
 * Everything else here is JK_BD4A8S4P's, NOT checked on this board: the
 * read-only build (model.mk) uses none of it
 */

#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>


/* Passive buzzer: PA15 = TIM2_CH1 with partial remap 1 (see buzzer.cpp) */
#define BUZZER_PORT GPIOA
#define BUZZER_PIN  GPIO15

/* Three chained 74HC595 (see shiftreg.h) */
#define SR_PORT  GPIOB
#define SR_SER   GPIO12		/* data */
#define SR_RCLK  GPIO13		/* latch */
#define SR_SRCLK GPIO14		/* shift clock */
#define SR_OE    GPIO15		/* output enable, active low */

/* 595 outputs the firmware keeps on all the time (shiftreg.h): power
 * hold (chip 0 Q0), Bluetooth module power (chip 0 Q4) */
#define SR_POWER_HOLD (1u << 0)
#define SR_BT_POWER   (1u << 4)

/* Chip 0 Q1, Q2 and chip 1 Q0: V21.02 sets them where 15.41 does
 * (0x0800a40c, 0x0800a51e); what they drive isn't checked on this board */
#define SR_PRECHARGE  (1u << 1)
#define SR_HEATER     (1u << 2)
#define SR_BALANCE    (1u << 8)

/* Cells: 8 balance taps. V21.02's tap table (0x080177fc): tap n = bit
 * 11 + n, cell n between taps n and n + 1, bit 6 odd cells, bit 7 even;
 * bits 9 / 10 a pair (0x0800a536). As JK_BD4A8S4P */
#define BOARD_CELLS  8
#define SR_POL_ODD   (1u << 6)
#define SR_POL_EVEN  (1u << 7)
#define SR_PRECHECK  (1u << 9)
#define SR_MEASURE   (1u << 10)
#define SR_TAP(n)    (1u << (11 + (n)))

/* Power button: PA1 through the ADC, as JK_BD4A8S4P. Checked on the V21F:
 * 6 mV released; held at start, the bootloader saw it (update mode) */
#define BUTTON_ADC_CHANNEL 1
#define BUTTON_PRESSED_MV  600

/* The smallest pack current the board reads, mA. Not checked on this
 * board: with V21.02's scale (below) 2 discharge counts, 1 after the
 * factory offset, are ~84 mA */
#define BOARD_CURRENT_MIN_MA 160

/* Cell voltage: the ADC reference, as V21.02 checks the EEPROM value
 * (0x08005c72): 2.35..2.55 V, else 2.447 (this board: 2.482). The 40 A
 * board's is 2.95..3.05, 3.0 (calib.cpp) */
#define BOARD_VREF_MIN     2.35f
#define BOARD_VREF_MAX     2.55f
#define BOARD_VREF_DEFAULT 2.447f

/* Cell mV = raw * divider * vref / 4096 (cells.cpp). V21.02: raw * 2500
 * >> 12, / 1000, * vref (0x0800c7e6, 2500 loaded at 0x0800c87c); the 40 A
 * board's 15.41: 1.68 */
#define BOARD_CELL_DIVIDER 2.5f

/* Cell readings' noise (balance_pick.h): ~3 mV, as on the 40 A board.
 * Balancing stops no lower */
#define BOARD_CELL_NOISE_MV 3

/* Balancer current, PA6 (balance.cpp): V21.02 scales it raw * 2500 /
 * 4096 (0x0800c9d4.., 15.41: 3000), mA = PA6 mV * 1000 / 510 (0x0800ca16;
 * 15.41 takes PA6 mV for mA), and compares that with setting 18 (max
 * balance current). Here: cell mA = 1.9 * PA6 mV, the
 * least-squares line through 0 of two clamp meter draws: 0.8 A at PA6
 * ~400 mV, 1.4 A at ~750 (within ~5 %; a line with an offset would show
 * ~115 mA with nothing flowing). The 40 A board: 0.416 * mV - 81 */
#define BOARD_ADC_MV         2500
#define BOARD_BAL_MA_PER_V   1900
#define BOARD_BAL_MA_OFFSET  0
#define BOARD_BAL_JK_DIV     510	// JK's mA = PA6 mV * 1000 / this

/* Current: V21.02's scale with the factory block at EEPROM 0x24f
 * (calib.cpp), not the 40 A board's 77.5 mA a count */
#define BOARD_CURRENT_STOCK_CAL 1

/* Current: how much the reading drifts with temperature, per kelvin of
 * the MOS sensor (next to the shunts), and the temperature it reads right
 * at; compensated in aux.cpp, tried live with the console's "cal tempco".
 * Off (0): the drift isn't known well enough. A 50 A charge from 26.0 to
 * 30.9 C pointed to about 280 ppm/K, +-170 (one count is 42 mA), if the
 * charger held its current */
#define BOARD_CURRENT_TEMPCO_PPM   0
#define BOARD_CURRENT_TEMPCO_REF_C 24

/* The app's system log (syslog.cpp): V21.02 keeps the current
 * calibration at 0x24f..0x25b and its own log at 0x25c..0x35c, where the
 * 40 A board's log is (0x256). Here past V21.02's last byte (0x376) and
 * this firmware's own records (to 0x4ff) */
#define BOARD_SYSLOG_ADDR 0x500

/* Bluetooth chip (HCG32P03/P0B): loses data sent in a burst (a 1 KB
 * update window did). V21.02 writes 150-byte pieces, 10 ms after each and
 * 50 ms after a frame (0x080028a8; the 150: its startup data, RAM
 * 0x2000002c). ble_uart.cpp does the same */
#define BOARD_BLE_PIECE        150
#define BOARD_BLE_GAP_MS       10
#define BOARD_BLE_FRAME_GAP_MS 50


/* Own consumption for the SOC (soc.cpp), mW, Bluetooth on / off: measured
 * on the V21F bench board with this firmware, ~29 V pack: 0.6 W / 0.5 W.
 * `soc self` overrides them (EEPROM 0x3ca) */
#define BOARD_SELF_MW      600
#define BOARD_SELF_MW_SAVE 500

/* Balancer PWM, kHz (balance.cpp; the original: draw 300, push 120). A
 * draw to full then a push to empty at ~1 A, this board's 1 uH coil,
 * the charge back: push 30 kHz 42 %, 120 52 %, 300 56-57 %, 450 57 %,
 * 600 56 % (draw 300); draw 150 54 %, 450 / 600 58 % (push 300). At
 * 30 kHz the coil, the transistor and the 220 uF filter capacitors ran
 * hot (thermal camera: 46 C at 25 C); at 600 the push switch (45 C).
 * Stock V21.02 on this board, timed by hand: draw ~51 s, push ~20 s at
 * the same current, ~39 % */
#define BOARD_BAL_DRAW_KHZ 300
#define BOARD_BAL_PUSH_KHZ 300

#endif
