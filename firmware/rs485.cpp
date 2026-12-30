#include <string.h>

#include <libopencm3/cm3/nvic.h>
#include <libopencm3/stm32/dma.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/usart.h>
#include <FreeRTOS.h>
#include <task.h>

#include "ble.h"
#include "ble_uart.h"
#include "board.h"
#include "jk_frames.h"
#include "jk_protocol.h"
#include "jk_write.h"
#include "log.h"
#include "modbus.h"
#include "protect.h"
#include "rs485.h"
#include "settings.h"
#include "syslog.h"
#include "update.h"

#define RS485_BAUD 115200
/* A request stopped this long in the middle: dropped (bytes from another
 * device on the bus, a client gone). Requests come in one go */
#define GAP_MS 20

/* Requests are at most 21 bytes (a 12-byte text write) */
#define RX_SIZE 64
static uint8_t rx_ring[RX_SIZE];
static uint32_t rx_pos;
static bool started;
static volatile uint32_t err_overrun, err_framing, err_noise;

/* As the Bluetooth UART: not above configMAX_SYSCALL_INTERRUPT_PRIORITY */
#define IRQ_PRIORITY (6 << 4)


static void uart_init()
{
	rcc_periph_clock_enable(RCC_GPIOA);
	rcc_periph_clock_enable(RCC_USART1);
	rcc_periph_clock_enable(RCC_DMA1);
	// From reset state: after the stock bootloader's update it jumps here
	// with USART1 running, a byte unread and an overrun flagged
	rcc_periph_reset_pulse(RST_USART1);
	// As stock: TX push-pull, RX pulled up (an open line reads idle)
	gpio_set_mode(GPIOA, GPIO_MODE_OUTPUT_50_MHZ, GPIO_CNF_OUTPUT_ALTFN_PUSHPULL, GPIO_USART1_TX);
	gpio_set(GPIOA, GPIO_USART1_RX);
	gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_PULL_UPDOWN, GPIO_USART1_RX);
	usart_set_baudrate(USART1, RS485_BAUD);
	usart_set_databits(USART1, 8);
	usart_set_stopbits(USART1, USART_STOPBITS_1);
	usart_set_parity(USART1, USART_PARITY_NONE);
	usart_set_flow_control(USART1, USART_FLOWCONTROL_NONE);
	usart_set_mode(USART1, USART_MODE_TX_RX);

	dma_channel_reset(DMA1, DMA_CHANNEL5);
	dma_set_peripheral_address(DMA1, DMA_CHANNEL5, (uint32_t)&USART1_DR);
	dma_set_memory_address(DMA1, DMA_CHANNEL5, (uint32_t)rx_ring);
	dma_set_number_of_data(DMA1, DMA_CHANNEL5, RX_SIZE);
	dma_set_read_from_peripheral(DMA1, DMA_CHANNEL5);
	dma_enable_memory_increment_mode(DMA1, DMA_CHANNEL5);
	dma_set_peripheral_size(DMA1, DMA_CHANNEL5, DMA_CCR_PSIZE_8BIT);
	dma_set_memory_size(DMA1, DMA_CHANNEL5, DMA_CCR_MSIZE_8BIT);
	dma_enable_circular_mode(DMA1, DMA_CHANNEL5);
	dma_set_priority(DMA1, DMA_CHANNEL5, DMA_CCR_PL_HIGH);
	dma_enable_half_transfer_interrupt(DMA1, DMA_CHANNEL5);
	dma_enable_transfer_complete_interrupt(DMA1, DMA_CHANNEL5);
	dma_enable_channel(DMA1, DMA_CHANNEL5);
	usart_enable_rx_dma(USART1);

	USART_CR1(USART1) |= USART_CR1_IDLEIE;
	USART_CR3(USART1) |= USART_CR3_EIE;
	nvic_set_priority(NVIC_USART1_IRQ, IRQ_PRIORITY);
	nvic_enable_irq(NVIC_USART1_IRQ);
	nvic_set_priority(NVIC_DMA1_CHANNEL5_IRQ, IRQ_PRIORITY);
	nvic_enable_irq(NVIC_DMA1_CHANNEL5_IRQ);
	usart_enable(USART1);
}


void usart1_isr()
{
	BaseType_t woken = pdFALSE;
	uint32_t sr = USART_SR(USART1);
	if (sr & USART_SR_ORE)
		++err_overrun;
	if (sr & USART_SR_FE)
		++err_framing;
	if (sr & USART_SR_NE)
		++err_noise;
	// These clear only with SR then DR (ble_uart.cpp)
	if (sr & (USART_SR_IDLE | USART_SR_ORE | USART_SR_FE | USART_SR_NE)) {
		(void)USART_DR(USART1);
		if (sr & USART_SR_IDLE)
			ble_uart_wake_from_isr(&woken);
	}
	portYIELD_FROM_ISR(woken);
}


void dma1_channel5_isr()
{
	BaseType_t woken = pdFALSE;
	dma_clear_interrupt_flags(DMA1, DMA_CHANNEL5, DMA_HTIF | DMA_TCIF | DMA_GIF);
	ble_uart_wake_from_isr(&woken);
	portYIELD_FROM_ISR(woken);
}


static size_t uart_read(uint8_t *buf, size_t len)
{
	uint32_t head = RX_SIZE - dma_get_number_of_data(DMA1, DMA_CHANNEL5);
	if (head >= RX_SIZE)
		head = 0;
	size_t n = 0;
	while (rx_pos != head && n < len) {
		buf[n++] = rx_ring[rx_pos];
		rx_pos = (rx_pos + 1) % RX_SIZE;
	}
	return n;
}


static void uart_write(const uint8_t *buf, size_t len)
{
	for (size_t i = 0; i < len; ++i)
		usart_send_blocking(USART1, buf[i]);
	while (!(USART_SR(USART1) & USART_SR_TC));
}


/* The Bluetooth task's send buffer and counter, while it polls */
static uint8_t *frame;
static uint8_t *counter;
static uint8_t out[8];		// write and error replies

static void send_frame()
{
	uart_write(frame, jk::FRAME_LEN);
	++*counter;
}


static uint8_t own_address()
{
	hw_lock();
	uint32_t a = setting::read(setting::ADDRESS);
	hw_unlock();
	return (uint8_t)a;
}


static void read_image(const modbus::Request &r, uint8_t address)
{
	modbus::Image which;
	uint16_t offset;
	modbus::read_place(r.reg, which, offset);
	if (which == modbus::SETTINGS)
		jk_frame_settings(frame, *counter);
	else if (which == modbus::LIVE)
		jk_frame_cell_info(frame, *counter);
	else
		jk_frame_device_info(frame, *counter);
	modbus::to_image(which, frame + 6);
	// In place: the head before the data, the CRC after (the frame's
	// head and checksum bytes leave room for both)
	uint8_t *data = frame + 6 + offset;
	uart_write(data - 3, modbus::reply_read(data - 3, address, data, r.count));
}


/* A write: 0 or the exception */
static uint8_t write(const modbus::Request &r, uint8_t address)
{
	modbus::Reg t;
	modbus::find_reg(r.reg, t);
	jk::Command cmd;
	modbus::to_command(t, r.data, cmd);

	switch (cmd.code) {
	case jk::CMD_DEVICE_INFO:
		jk_frame_device_info(frame, *counter);
		send_frame();
		break;
	case jk::CMD_CELL_INFO:
		// The monitor's 0x161e: the settings frame (stock)
		jk_frame_settings(frame, *counter);
		send_frame();
		break;
	case 0xc3:
		jk_frame_cell_info(frame, *counter);
		send_frame();
		break;
	case 0xa1: {
		uint8_t log[SYSLOG_FRAME];
		hw_lock();
		bool ok = syslog_read(log);
		hw_unlock();
		if (!ok)
			return modbus::EX_VALUE;
		jk::build_syslog(frame, *counter, log);
		send_frame();
		break;
	}
	case 0xff:
		// As the app's: into the bootloader, which takes XMODEM here
		log_printf("rs485: update asked");
		uart_write(out, modbus::reply_write(out, address, r.reg, r.count));
		vTaskDelay(pdMS_TO_TICKS(20));
		update_enter();
	default: {
		if (READONLY) {
			log_printf("rs485: write 0x%02x refused, read-only build", cmd.code);
			return modbus::EX_VALUE;
		}
		uint8_t changed = 0;
		uint8_t res = jk_write(cmd, changed);
		log_printf("rs485: write %04x (code 0x%02x): %s", r.reg, cmd.code,
			res == jk::ACK_OK ? "done" : "refused");
		if (res != jk::ACK_OK)
			return modbus::EX_VALUE;
		if (cmd.code == 0x9b)
			ble_name_changed();
		if (changed) {
			jk_frames_reread();
			if (changed & JK_CHANGED_SETTINGS)
				protect_reload();
		}
		break;
	}
	}
	uart_write(out, modbus::reply_write(out, address, r.reg, r.count));
	return 0;
}


static void handle(const uint8_t *p, size_t n)
{
	uint8_t address = own_address();
	if (p[0] != address)
		return;			// another device's, or not a request
	modbus::Request r;
	uint8_t ex = modbus::parse(p, n, r);
	if (!ex && r.function == 0x03) {
		read_image(r, address);
		return;
	}
	if (!ex)
		ex = write(r, address);
	if (ex) {
		log_printf("rs485: function 0x%02x register %04x: exception %u", r.function, r.reg, ex);
		uart_write(out, modbus::reply_error(out, address, r.function, ex));
	}
}


static uint8_t req[24];	// the longest taken is 21 bytes
static size_t req_n, skip;
static TickType_t last_byte;
static uint32_t seen_errors;

void rs485_poll(uint8_t *f, uint8_t &c)
{
	if (!started)
		return;
	frame = f;
	counter = &c;
	uint32_t e = err_overrun + err_framing + err_noise;
	if (e != seen_errors) {
		log_printf("rs485: uart errors: overrun %lu, framing %lu, noise %lu",
			(unsigned long)err_overrun, (unsigned long)err_framing, (unsigned long)err_noise);
		seen_errors = e;
	}
	TickType_t now = xTaskGetTickCount();
	uint8_t buf[32];
	size_t got;
	while ((got = uart_read(buf, sizeof buf))) {
		// Stopped short before these: dropped
		if ((req_n || skip) && now - last_byte > pdMS_TO_TICKS(GAP_MS))
			req_n = skip = 0;
		last_byte = now;
		for (size_t i = 0; i < got; ++i) {
			if (skip) {
				--skip;
				continue;
			}
			if (req_n < sizeof req)
				req[req_n++] = buf[i];
			for (;;) {
				size_t len = modbus::request_len(req, req_n);
				if (!len || req_n < len)
					break;
				if (len > sizeof req) {
					// Longer than any taken here (the settings import): its
					// bytes skipped as they come
					skip = len - req_n;
					req_n = 0;
					break;
				}
				handle(req, len);
				memmove(req, req + len, req_n - len);
				req_n -= len;
			}
		}
	}
	if ((req_n || skip) && now - last_byte > pdMS_TO_TICKS(GAP_MS))
		req_n = skip = 0;
}


TickType_t rs485_wait()
{
	if (!started || !(req_n || skip))
		return portMAX_DELAY;
	int32_t left = (int32_t)(last_byte + pdMS_TO_TICKS(GAP_MS) + 1 - xTaskGetTickCount());
	return left > 0 ? (TickType_t)left : 0;
}


void rs485_start()
{
	uart_init();
	started = true;
}
