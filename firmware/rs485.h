#ifndef RS485_H
#define RS485_H

/*
 * RS485 on USART1 (PA9 TX, PA10 RX), 115200 8N1: "JK BMS RS485 Modbus
 * V1.0" (modbus.h), as stock V21.02 has it there. JK-BMS-MONITOR and
 * other clients read the images and write settings; the monitor's frame
 * requests (0x161c device info, 0x161e settings, 0x1620 live data) get
 * the Bluetooth frames, and 0x1626 resets into the bootloader, which
 * takes the monitor's XMODEM update on the same line.
 *
 * The board drives no direction pin (stock sets up only PA9 and PA10):
 * the transceiver or JK's RS485 adapter turns the line itself.
 * Receive by DMA (DMA1 channel 5), circular, as the Bluetooth UART. The
 * Bluetooth task serves it (ble.cpp), in its send buffer: no task of its
 * own, the 40 A board has no RAM for one. Its interrupts wake that task.
 */
#include <stdint.h>
#include <FreeRTOS.h>

void rs485_start();
/* The Bluetooth task: requests that came, answered; frame / counter its
 * send buffer. Not while that holds a frame coming in */
void rs485_poll(uint8_t *frame, uint8_t &counter);
/* How long that task may wait before rs485_poll() is due again */
TickType_t rs485_wait();

#endif
