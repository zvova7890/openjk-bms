#include <libopencm3/stm32/dma.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/usart.h>
#include <libopencm3/cm3/nvic.h>

#include <FreeRTOS.h>
#include <semphr.h>
#include <task.h>

#include "ble_uart.h"
#include "board.h"

#define BLE_BAUD 115200

/* A module that loses a burst (board.h): BOARD_BLE_PIECE bytes, then
 * BOARD_BLE_GAP_MS, counted across writes (a pause that long starts a new
 * piece); after a frame BOARD_BLE_FRAME_GAP_MS. Off without it */
#ifndef BOARD_BLE_PIECE
#define BOARD_BLE_PIECE 0
#define BOARD_BLE_GAP_MS 0
#endif
#ifndef BOARD_BLE_FRAME_GAP_MS
#define BOARD_BLE_FRAME_GAP_MS 0
#endif
#if BOARD_BLE_PIECE
static size_t piece;			// bytes in the piece so far
static TickType_t tx_at;		// the last write's end
#endif
static TickType_t hold_until;	// no write before (after a frame)
static bool holding;

/* Receive by DMA (DMA1 channel 6, USART2 RX) into a ring, circular: the
 * bytes land whatever holds the interrupts off. An interrupt only wakes
 * the reader: the line idle after a burst, or half / all of the ring
 * filled. With the receive interrupt, a byte read later than one byte time
 * (87 us) was lost to an overrun */
#define RX_SIZE 256
static uint8_t rx_ring[RX_SIZE];
static uint32_t rx_pos;			// read up to here
static SemaphoreHandle_t rx_ready;
static SemaphoreHandle_t tx_lock;
/* Interrupt priority: calls FreeRTOS, so not above
 * configMAX_SYSCALL_INTERRUPT_PRIORITY (5) */
#define IRQ_PRIORITY (6 << 4)


void ble_uart_pins(bool on)
{
	if( on ) {
		gpio_set_mode(GPIOA, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_ALTFN_PUSHPULL, GPIO_USART2_TX);
		gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, GPIO_USART2_RX);
	} else {
		gpio_clear(GPIOA, GPIO_USART2_TX | GPIO_USART2_RX);	// pull-down
		gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_PULL_UPDOWN,
			GPIO_USART2_TX | GPIO_USART2_RX);
	}
}


void ble_uart_init()
{
	rx_ready = xSemaphoreCreateBinary();
	tx_lock = xSemaphoreCreateMutex();

	rcc_periph_clock_enable(RCC_GPIOA);
	rcc_periph_clock_enable(RCC_USART2);
	rcc_periph_clock_enable(RCC_DMA1);
	// From reset state, whatever a bootloader left (rs485.cpp)
	rcc_periph_reset_pulse(RST_USART2);

	ble_uart_pins(true);

	usart_set_baudrate(USART2, BLE_BAUD);
	usart_set_databits(USART2, 8);
	usart_set_stopbits(USART2, USART_STOPBITS_1);
	usart_set_parity(USART2, USART_PARITY_NONE);
	usart_set_flow_control(USART2, USART_FLOWCONTROL_NONE);
	usart_set_mode(USART2, USART_MODE_TX_RX);

	dma_channel_reset(DMA1, DMA_CHANNEL6);
	dma_set_peripheral_address(DMA1, DMA_CHANNEL6, (uint32_t)&USART2_DR);
	dma_set_memory_address(DMA1, DMA_CHANNEL6, (uint32_t)rx_ring);
	dma_set_number_of_data(DMA1, DMA_CHANNEL6, RX_SIZE);
	dma_set_read_from_peripheral(DMA1, DMA_CHANNEL6);
	dma_enable_memory_increment_mode(DMA1, DMA_CHANNEL6);
	dma_set_peripheral_size(DMA1, DMA_CHANNEL6, DMA_CCR_PSIZE_8BIT);
	dma_set_memory_size(DMA1, DMA_CHANNEL6, DMA_CCR_MSIZE_8BIT);
	dma_enable_circular_mode(DMA1, DMA_CHANNEL6);
	dma_set_priority(DMA1, DMA_CHANNEL6, DMA_CCR_PL_HIGH);
	dma_enable_half_transfer_interrupt(DMA1, DMA_CHANNEL6);
	dma_enable_transfer_complete_interrupt(DMA1, DMA_CHANNEL6);
	dma_enable_channel(DMA1, DMA_CHANNEL6);
	usart_enable_rx_dma(USART2);

	// Idle line: a burst ended. Errors (overrun, framing, noise): counted
	USART_CR1(USART2) |= USART_CR1_IDLEIE;
	USART_CR3(USART2) |= USART_CR3_EIE;

	nvic_set_priority(NVIC_USART2_IRQ, IRQ_PRIORITY);
	nvic_enable_irq(NVIC_USART2_IRQ);
	nvic_set_priority(NVIC_DMA1_CHANNEL6_IRQ, IRQ_PRIORITY);
	nvic_enable_irq(NVIC_DMA1_CHANNEL6_IRQ);

	usart_enable(USART2);
}


static volatile uint32_t err_overrun, err_framing, err_noise, err_full;
static volatile uint32_t rx_halves;	// half rings filled since the reader caught up

void usart2_isr()
{
	BaseType_t woken = pdFALSE;
	uint32_t sr = USART_SR(USART2);
	if (sr & USART_SR_ORE)
		++err_overrun;
	if (sr & USART_SR_FE)
		++err_framing;
	if (sr & USART_SR_NE)
		++err_noise;
	// Every flag here clears only with SR then DR: one left set fires this
	// again at once, forever (a break, the module off: framing). The DMA
	// took the last byte already (within ns, the next is >= 87 us away)
	if (sr & (USART_SR_IDLE | USART_SR_ORE | USART_SR_FE | USART_SR_NE)) {
		(void)USART_DR(USART2);
		if (sr & USART_SR_IDLE)
			xSemaphoreGiveFromISR(rx_ready, &woken);
	}
	portYIELD_FROM_ISR(woken);
}


void dma1_channel6_isr()
{
	BaseType_t woken = pdFALSE;
	dma_clear_interrupt_flags(DMA1, DMA_CHANNEL6, DMA_HTIF | DMA_TCIF | DMA_GIF);
	// More than a whole ring the reader hasn't caught up with: lost
	if (++rx_halves > 2)
		++err_full;
	xSemaphoreGiveFromISR(rx_ready, &woken);
	portYIELD_FROM_ISR(woken);
}


void ble_uart_errors(BleUartErrors &e)
{
	e.overrun = err_overrun;
	e.framing = err_framing;
	e.noise = err_noise;
	e.full = err_full;
}


/* Single reader (the Bluetooth task) */
size_t ble_uart_read(uint8_t *buf, size_t len, TickType_t timeout)
{
	TimeOut_t t;
	vTaskSetTimeOutState(&t);
	bool woken = false;
	for (;;) {
		uint32_t head = RX_SIZE - dma_get_number_of_data(DMA1, DMA_CHANNEL6);
		if (head >= RX_SIZE)
			head = 0;
		size_t n = 0;
		while (rx_pos != head && n < len) {
			buf[n++] = rx_ring[rx_pos];
			rx_pos = (rx_pos + 1) % RX_SIZE;
		}
		// Less than half a ring left unread: counted from none again
		if ((head + RX_SIZE - rx_pos) % RX_SIZE < RX_SIZE / 2)
			rx_halves = 0;
		if (n || woken)
			return n;
		if (xTaskCheckForTimeOut(&t, &timeout) == pdTRUE)
			return 0;
		woken = xSemaphoreTake(rx_ready, timeout) == pdTRUE;
	}
}


void ble_uart_wake_from_isr(BaseType_t *woken)
{
	xSemaphoreGiveFromISR(rx_ready, woken);
}


void ble_uart_write(const uint8_t *buf, size_t len)
{
	// Log lines come from any task, keep them out of the middle of a frame
	bool locked = xTaskGetSchedulerState() == taskSCHEDULER_RUNNING;
	if( locked )
		xSemaphoreTake(tx_lock, portMAX_DELAY);

#if BOARD_BLE_PIECE
	if( locked ) {
		TickType_t now = xTaskGetTickCount();
		if( holding ) {
			if( (int32_t)(hold_until - now) > 0 )
				vTaskDelay(hold_until - now);
			holding = false;
			piece = 0;
		} else if( now - tx_at >= pdMS_TO_TICKS(BOARD_BLE_GAP_MS) ) {
			piece = 0;
		}
		for( size_t i = 0; i < len; ++i ) {
			if( piece >= BOARD_BLE_PIECE ) {
				vTaskDelay(pdMS_TO_TICKS(BOARD_BLE_GAP_MS));
				piece = 0;
			}
			usart_send_blocking(USART2, buf[i]);
			++piece;
		}
		tx_at = xTaskGetTickCount();
	} else
#endif
	{
		for( size_t i = 0; i < len; ++i )
			usart_send_blocking(USART2, buf[i]);
	}

	if( locked )
		xSemaphoreGive(tx_lock);
}


void ble_uart_frame_done()
{
	if( !BOARD_BLE_FRAME_GAP_MS || xTaskGetSchedulerState() != taskSCHEDULER_RUNNING )
		return;
	xSemaphoreTake(tx_lock, portMAX_DELAY);
	hold_until = xTaskGetTickCount() + pdMS_TO_TICKS(BOARD_BLE_FRAME_GAP_MS);
	holding = true;
	xSemaphoreGive(tx_lock);
}
