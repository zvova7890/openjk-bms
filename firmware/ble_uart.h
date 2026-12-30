#ifndef BLE_UART_H
#define BLE_UART_H

#include <stddef.h>
#include <stdint.h>

#include <FreeRTOS.h>

/*
 * USART2 to the BK3432 Bluetooth module, 115200 8N1.
 * PA3 = RX (BK3432 TX, confirmed with tools/uart-capture), PA2 = TX.
 */

void ble_uart_init();

/* Waits up to timeout for at least one byte, returns how many were read:
 * 0 also when woken by ble_uart_wake_from_isr() */
size_t ble_uart_read(uint8_t *buf, size_t len, TickType_t timeout);
/* Wakes the reader (RS485 bytes came: rs485.cpp), from an interrupt */
void ble_uart_wake_from_isr(BaseType_t *woken);

/* The pins while the module is unpowered: off = both pulled down, so PA2
 * (idle high) doesn't feed the module through its RX pin and keep it half
 * alive; it then doesn't reset cleanly when its power returns. on = the
 * USART again */
void ble_uart_pins(bool on);
/* Receive errors since start (diagnostics: where a byte goes missing).
 * overrun: a byte came before the last was read (the interrupt held off
 * too long), lost. framing / noise: the line itself. full: the receive
 * buffer, the task behind */
struct BleUartErrors
{
	uint32_t overrun, framing, noise, full;
};
void ble_uart_errors(BleUartErrors &e);

/* Blocks until everything is in the transmitter, task safe. With
 * BOARD_BLE_PIECE (board.h) paced: that many bytes, then a pause */
void ble_uart_write(const uint8_t *buf, size_t len);
/* After a whole frame: the next write waits BOARD_BLE_FRAME_GAP_MS
 * (board.h; nothing without it) */
void ble_uart_frame_done();

#endif
