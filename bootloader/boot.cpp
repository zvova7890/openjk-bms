/*
 * Bootloader: firmware update over the Bluetooth module (docs/update.md).
 *
 * At reset it starts the application at once, with the watchdog running
 * (BOOT_WATCHDOG_MS, update.h), unless:
 *  - the application asked for an update (UPDATE_FLAG in BKP_DR1; or a
 *    stock V21 application, 0x5aa5 at 0x08001c00: erased, then here),
 *  - there's no valid application,
 *  - RESCUE_AFTER starts in a row didn't get far (BOOT_COUNT_TAG in
 *    BKP_DR1: the application clears it once it runs well): rescue,
 *  - the button is held BUTTON_RESCUE_MS while it starts (a beep: let go).
 * Then it holds the power on, runs the clock and USART2 as the application
 * does and serves update frames from tools/ble-update.py; with a valid
 * application it starts it again after RESCUE_MS without a frame.
 *
 * Valid application: its first word (initial stack pointer) points into
 * RAM and its reset vector into the application area. The first word is
 * written last, only after the whole image's CRC32 matched, so an
 * interrupted update leaves it erased and the bootloader keeps waiting.
 *
 * Frames, both ways (stop and wait: one request, one reply):
 *   B1 7E <cmd> <len> <payload, len bytes> <crc16 lo> <crc16 hi>
 * crc16: CCITT (0x1021, init 0xffff) over cmd, len and the payload. A reply
 * has cmd | 0x80 and the status as the first payload byte.
 *
 *   01 HELLO                    -> version, app address u32, app max u32,
 *                                  page size u16, app valid u8, CRC32 of
 *                                  the bootloader's 8 KB u32, why it
 *                                  stays u8 (0 asked, 1 no application,
 *                                  2 rescue, 3 button)
 *   02 ERASE  size u32          -> erases the pages for size bytes
 *   03 WRITE  offset u32, data  -> programs data (even length) at the
 *                                  application address + offset; the
 *                                  first word is kept for FINISH. Same
 *                                  data again is fine (retries). The
 *                                  reply repeats the offset: the host
 *                                  keeps several WRITEs in flight
 *   04 FINISH size u32, crc u32 -> CRC32 (zlib) of the image; on a match
 *                                  writes the first word
 *   05 BOOT                     -> reset into the application
 *   06 SELF   size u32          -> a new bootloader: up to 8 KB into
 *                                  a RAM buffer, flash untouched. WRITE then
 *                                  fills the buffer, FINISH checks it
 *                                  (CRC32, linked at 0x08000000); ERASE
 *                                  goes back to the application
 *   07 INSTALL                  -> after a good FINISH: replies, then
 *                                  writes the 8 KB from RAM (self_install)
 *                                  and resets. About 0.2 s with no
 *                                  bootloader: a power loss then needs SWD
 *
 * Status: 0 ok, 1 bad length or arguments, 2 not erased, 3 verify failed,
 * 4 flash error, 5 unknown command, 6 CRC mismatch, 7 not an image for
 * this address.
 */

#include <stdint.h>
#include <string.h>

#include <libopencm3/cm3/scb.h>
#include <libopencm3/cm3/systick.h>
#include <libopencm3/stm32/adc.h>
#include <libopencm3/stm32/dbgmcu.h>
#include <libopencm3/stm32/dma.h>
#include <libopencm3/stm32/f1/bkp.h>
#include <libopencm3/stm32/flash.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/iwdg.h>
#include <libopencm3/stm32/pwr.h>
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/usart.h>

#include "board.h"		// the model's (Makefile MODEL)
#include "../firmware/update.h"
#include "self_install.h"

#define VERSION 6


/* The vectors and start-up, instead of libopencm3's (its table has every
 * interrupt: 336 bytes). No interrupts here: a fault waits for the
 * watchdog, if it runs */
extern unsigned _data_loadaddr, _data, _edata, _ebss, _stack;
extern "C" void reset_handler();
int main();

static void hang()
{
	for (;;);
}

extern "C" __attribute__((section(".vectors"), used))
void (*const vector_table[16])() = {
	(void (*)())&_stack, reset_handler,
	hang, hang, hang, hang, hang,	// NMI, hard, MPU, bus, usage fault
	0, 0, 0, 0, hang, hang, 0,	// SVC, debug monitor
	hang, hang,			// PendSV, SysTick
};

extern "C" void reset_handler()
{
	unsigned *src = &_data_loadaddr, *dst = &_data;
	while (dst < &_edata)
		*dst++ = *src++;
	while (dst < &_ebss)
		*dst++ = 0;
	SCB_CCR |= SCB_CCR_STKALIGN;
	main();
	hang();
}

#define CMD_HELLO  0x01
#define CMD_ERASE  0x02
#define CMD_WRITE  0x03
#define CMD_FINISH 0x04
#define CMD_BOOT   0x05
#define CMD_SELF    0x06
#define CMD_INSTALL 0x07


enum : uint8_t {
	ST_OK = 0,
	ST_ARGS = 1,
	ST_NOT_ERASED = 2,
	ST_VERIFY = 3,
	ST_FLASH = 4,
	ST_UNKNOWN = 5,
	ST_CRC = 6,
	ST_NOT_IMAGE = 7,
};

#define MAX_PAYLOAD 240

/* No frame for this long: start a valid application again; with none,
 * release the power hold (the button brings it back) */
#define IDLE_APP_MS   RESCUE_MS
#define IDLE_POWER_MS 600000u

/* Why it stays: HELLO's last byte */
enum : uint8_t { WHY_ASKED = 0, WHY_NO_APP = 1, WHY_RESCUE = 2, WHY_BUTTON = 3 };
static uint8_t why;


/* ---- application check and start ---- */

static bool image_ok(uint32_t sp, uint32_t pc)
{
	return sp > RAM_START && sp <= RAM_END && (sp & 3) == 0
		&& (pc & 1) && pc >= APP_ADDR && pc < FLASH_BASE_ADDR + FLASH_TOTAL;
}


static bool app_valid()
{
	const uint32_t *v = (const uint32_t *)APP_ADDR;
	return image_ok(v[0], v[1]);
}


static void __attribute__((noreturn)) start_app()
{
	const uint32_t *v = (const uint32_t *)APP_ADDR;
	SCB_VTOR = APP_ADDR;
	__asm__ volatile(
		"msr msp, %0\n"
		"bx %1\n"
		:: "r"(v[0]), "r"(v[1]));
	__builtin_unreachable();
}


/* ---- power hold: the 74HC595 chain as shiftreg.cpp, no FreeRTOS ---- */

static void settle()
{
	__asm__ volatile("nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop");
}


static void power_hold()
{
	rcc_periph_clock_enable(RCC_GPIOB);
	gpio_set(SR_PORT, SR_OE);
	gpio_clear(SR_PORT, SR_SER | SR_SRCLK | SR_RCLK);
	gpio_set_mode(SR_PORT, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL,
		SR_OE | SR_SER | SR_SRCLK | SR_RCLK);

	// Power hold and Bluetooth power only: balancer, cell taps off
	uint32_t v = SR_POWER_HOLD | SR_BT_POWER;
	for( int i = 23; i >= 0; --i ) {
		if( v & (1u << i) )
			gpio_set(SR_PORT, SR_SER);
		else
			gpio_clear(SR_PORT, SR_SER);
		settle();
		gpio_set(SR_PORT, SR_SRCLK);
		settle();
		gpio_clear(SR_PORT, SR_SRCLK);
	}
	settle();
	gpio_set(SR_PORT, SR_RCLK);
	settle();
	gpio_clear(SR_PORT, SR_RCLK);
	gpio_clear(SR_PORT, SR_OE);	// outputs on: the power stays
}


static void power_release()
{
	gpio_set(SR_PORT, SR_OE);
}


/* ---- time: SysTick counted by polling, 1 ms ---- */

static uint32_t ms;

static uint32_t now()
{
	// The application's watchdog, if a reset left it running (harmless
	// when it isn't): the main loop and the erase loop come through here
	IWDG_KR = IWDG_KR_RESET;
	if( systick_get_countflag() )
		++ms;
	return ms;
}


/* ---- backup register 1, the watchdog ---- */

static void set_dr1(uint16_t v)
{
	pwr_disable_backup_domain_write_protect();
	BKP_DR1 = v;
	pwr_enable_backup_domain_write_protect();
}


/* The longest period (update.h, BOOT_WATCHDOG_MS); stops while a probe
 * holds the core. Once on only a reset stops it: now() feeds it here, the
 * application from its first protection pass */
static void watchdog_start()
{
	DBGMCU_CR |= DBGMCU_CR_IWDG_STOP;
	IWDG_KR = IWDG_KR_UNLOCK;
	IWDG_PR = 6;		// LSI / 256
	IWDG_RLR = 0xfff;
	IWDG_KR = IWDG_KR_START;
	IWDG_KR = IWDG_KR_RESET;
}


/* ---- the button (ADC, VREFINT for the scale) and the buzzer ---- */

static_assert(BUTTON_ADC_CHANNEL < 8, "the button's ADC channel is PA0..PA7");

static uint16_t adc_once(uint8_t ch)
{
	ADC_SQR3(ADC1) = ch;
	ADC_CR2(ADC1) = ADC_CR2_ADON | ADC_CR2_TSVREFE;	// ADON again: converts
	while (!(ADC_SR(ADC1) & ADC_SR_EOC));
	return (uint16_t)ADC_DR(ADC1);
}


static uint32_t button_mv()
{
	uint32_t ref = adc_once(17);			// VREFINT, 1.20 V
	uint32_t b = adc_once(BUTTON_ADC_CHANNEL);
	return ref ? b * 1200 / ref : 0;
}


static void wait_ms(uint32_t n)
{
	uint32_t t = now();
	while (now() - t < n);
}


/* A tone by hand on the buzzer pin, about 1 kHz: SysTick's half periods */
static void beep(uint32_t n)
{
	rcc_periph_clock_enable(RCC_GPIOA);
	rcc_periph_clock_enable(RCC_AFIO);
	gpio_primary_remap(AFIO_MAPR_SWJ_CFG_JTAG_OFF_SW_ON, 0);	// PA15: JTDI
	gpio_set_mode(BUZZER_PORT, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, BUZZER_PIN);
	uint32_t t = now();
	bool half = false;
	while (now() - t < n) {
		bool h = STK_CVR > STK_RVR / 2;
		if (h != half) {
			half = h;
			gpio_toggle(BUZZER_PORT, BUZZER_PIN);
		}
	}
	gpio_clear(BUZZER_PORT, BUZZER_PIN);
}


/* Pressed at the start (a press powers the board): hold the power and wait
 * for the release; still held after BUTTON_RESCUE_MS: a beep, update mode.
 * The ADC and the pin go back as reset left them */
static bool button_rescue()
{
	rcc_periph_clock_enable(RCC_GPIOA);
	rcc_periph_clock_enable(RCC_ADC1);
	gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_ANALOG, 1u << BUTTON_ADC_CHANNEL);
	ADC_SMPR1(ADC1) = 7u << 21;			// ch17: 239.5 cycles
	ADC_SMPR2(ADC1) = 7u << (3 * BUTTON_ADC_CHANNEL);
	ADC_SQR1(ADC1) = 0;
	ADC_CR2(ADC1) = ADC_CR2_ADON | ADC_CR2_TSVREFE;	// power up
	wait_ms(2);
	ADC_CR2(ADC1) |= ADC_CR2_RSTCAL;
	while (ADC_CR2(ADC1) & ADC_CR2_RSTCAL);
	ADC_CR2(ADC1) |= ADC_CR2_CAL;
	while (ADC_CR2(ADC1) & ADC_CR2_CAL);

	bool held = false;
	if (button_mv() > BUTTON_PRESSED_MV) {
		power_hold();
		uint32_t t = now();
		while (button_mv() > BUTTON_PRESSED_MV - 200) {
			if (now() - t >= BUTTON_RESCUE_MS) {
				held = true;
				beep(300);
				break;
			}
		}
	}
	ADC_CR2(ADC1) = 0;
	rcc_periph_reset_pulse(RST_ADC1);
	rcc_periph_clock_disable(RCC_ADC1);
	gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, 1u << BUTTON_ADC_CHANNEL);
	return held;
}


/* ---- USART2, as ble_uart.cpp; receive by DMA into a ring ----
 * The host keeps several frames in flight, so bytes keep coming while
 * the CPU stalls on flash writes. DMA (channel 6 = USART2_RX) doesn't
 * need the flash and keeps up */

/* The bus clocks once clock_72mhz() ran (main) */
#define APB1_HZ 36000000u
#define APB2_HZ 72000000u

/* 115200 8N1, receiving into buf by DMA (circular). clock: the USART's bus */
static void uart_dma(uint32_t usart, uint32_t clock, uint8_t ch, uint8_t *buf, uint32_t n)
{
	DMA_CPAR(DMA1, ch) = (uint32_t)&USART_DR(usart);
	DMA_CMAR(DMA1, ch) = (uint32_t)buf;
	DMA_CNDTR(DMA1, ch) = n;
	DMA_CCR(DMA1, ch) = DMA_CCR_MINC | DMA_CCR_CIRC | DMA_CCR_EN;
	USART_BRR(usart) = (clock + 115200 / 2) / 115200;
	USART_CR3(usart) = USART_CR3_DMAR;
	USART_CR1(usart) = USART_CR1_UE | USART_CR1_TE | USART_CR1_RE;
}


#define RING 2048
static uint8_t ring[RING];
static unsigned ring_rd;

static void uart_init()
{
	rcc_periph_clock_enable(RCC_GPIOA);
	rcc_periph_clock_enable(RCC_USART2);
	rcc_periph_clock_enable(RCC_DMA1);
	gpio_set_mode(GPIOA, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_ALTFN_PUSHPULL, GPIO_USART2_TX);
	gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, GPIO_USART2_RX);
	uart_dma(USART2, APB1_HZ, DMA_CHANNEL6, ring, RING);
}


static int uart_get()
{
	unsigned wr = RING - DMA_CNDTR(DMA1, DMA_CHANNEL6);
	if( wr == RING )
		wr = 0;
	if( ring_rd == wr )
		return -1;
	uint8_t b = ring[ring_rd];
	ring_rd = (ring_rd + 1) % RING;
	return b;
}


static void uart_put(const uint8_t *p, unsigned n)
{
	while( n-- )
		usart_send_blocking(USART2, *p++);
	while( !(USART_SR(USART2) & USART_SR_TC) );
}


/* ---- checksums ---- */

static uint16_t crc16(uint16_t crc, const uint8_t *p, unsigned n)
{
	while( n-- ) {
		crc ^= (uint16_t)(*p++ << 8);
		for( int k = 0; k < 8; ++k )
			crc = crc & 0x8000 ? (uint16_t)(crc << 1 ^ 0x1021) : (uint16_t)(crc << 1);
	}
	return crc;
}


static uint32_t crc32_byte(uint32_t crc, uint8_t b)
{
	crc ^= b;
	for( int k = 0; k < 8; ++k )
		crc = crc & 1 ? crc >> 1 ^ 0xedb88320u : crc >> 1;
	return crc;
}


static uint32_t get_u32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}


static void put_u32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}


/* ---- replies ---- */

static void reply(uint8_t cmd, uint8_t status, const uint8_t *data = nullptr, unsigned n = 0)
{
	uint8_t f[6 + 1 + 16];
	f[0] = 0xb1;
	f[1] = 0x7e;
	f[2] = (uint8_t)(cmd | 0x80);
	f[3] = (uint8_t)(1 + n);
	f[4] = status;
	if( n )
		memcpy(f + 5, data, n);
	uint16_t c = crc16(0xffff, f + 2, 3 + n);
	f[5 + n] = (uint8_t)c;
	f[6 + n] = (uint8_t)(c >> 8);
	uart_put(f, 7 + n);
}


/* ---- flash ---- */

static uint32_t erased;			// bytes erased this session
static uint32_t first_word = 0xffffffffu;	// kept back until FINISH


/* Flash by its registers: libopencm3's also handles the XL parts' second
 * bank, more than the bootloader's 6 KB can spare */
static void flash_open()
{
	FLASH_KEYR = FLASH_KEYR_KEY1;
	FLASH_KEYR = FLASH_KEYR_KEY2;
}


static void flash_close()
{
	FLASH_CR = FLASH_CR_LOCK;
}


/* The operation in FLASH_CR started: wait for it, then stop it */
static bool flash_done()
{
	while (FLASH_SR & FLASH_SR_BSY);
	uint32_t sr = FLASH_SR;
	FLASH_SR = FLASH_SR_EOP | FLASH_SR_PGERR | FLASH_SR_WRPRTERR;
	FLASH_CR = 0;
	return !(sr & (FLASH_SR_PGERR | FLASH_SR_WRPRTERR));
}


static bool flash_half(uint32_t a, uint16_t h)
{
	FLASH_CR = FLASH_CR_PG;
	*(volatile uint16_t *)a = h;
	return flash_done() && *(volatile uint16_t *)a == h;
}


/* Erased and checked blank */
static bool flash_page(uint32_t a)
{
	FLASH_CR = FLASH_CR_PER;
	FLASH_AR = a;
	FLASH_CR = FLASH_CR_PER | FLASH_CR_STRT;
	bool ok = flash_done();
	for (uint32_t k = 0; ok && k < FLASH_PAGE; k += 4)
		ok = *(volatile uint32_t *)(a + k) == 0xffffffffu;
	return ok;
}


/* The first word, kept back: the image becomes valid */
static bool write_first_word()
{
	flash_open();
	bool ok = flash_half(APP_ADDR, (uint16_t)first_word)
		&& flash_half(APP_ADDR + 2, (uint16_t)(first_word >> 16));
	flash_close();
	return ok;
}


static uint8_t erase_to(uint32_t end);

static uint8_t do_erase(uint32_t size)
{
	if( size == 0 )
		return ST_ARGS;
	// The first page goes first: from then on there's no valid application
	// until FINISH, so a reset stays here
	erased = 0;
	first_word = 0xffffffffu;
	return erase_to((size + FLASH_PAGE - 1) / FLASH_PAGE * FLASH_PAGE);
}


/* XMODEM (below): pages erased as the blocks reach them, the first one
 * at once. 0 or a status */
static uint8_t erase_to(uint32_t end)
{
	if (end > APP_MAX)
		return ST_ARGS;
	flash_open();
	while (erased < end) {
		if (!flash_page(APP_ADDR + erased)) {
			flash_close();
			return ST_FLASH;
		}
		erased += FLASH_PAGE;
		now();
	}
	flash_close();
	return ST_OK;
}


static uint8_t do_write(uint32_t offset, const uint8_t *data, unsigned n)
{
	if( (offset & 1) || (n & 1) || n == 0 )
		return ST_ARGS;
	if( offset + n > erased )
		return ST_NOT_ERASED;

	flash_open();
	for( unsigned i = 0; i < n; i += 2 ) {
		uint32_t off = offset + i;
		uint16_t h = (uint16_t)(data[i] | data[i + 1] << 8);
		if( off < 4 ) {
			// The first word: kept until the image checked out
			uint32_t shift = off * 8;
			first_word = (first_word & ~(0xffffu << shift)) | (uint32_t)h << shift;
			continue;
		}
		volatile uint16_t *a = (volatile uint16_t *)(APP_ADDR + off);
		if( *a == h )
			continue;	// a retry: already there
		if (*a != 0xffff || !flash_half((uint32_t)a, h)) {
			flash_close();
			return ST_VERIFY;
		}
	}
	flash_close();
	return ST_OK;
}


static uint8_t do_finish(uint32_t size, uint32_t crc)
{
	if( size < 8 || size > erased )
		return ST_ARGS;

	uint32_t c = 0xffffffffu;
	for( uint32_t i = 0; i < size; ++i ) {
		uint8_t b = i < 4 ? (uint8_t)(first_word >> (i * 8)) : *(volatile uint8_t *)(APP_ADDR + i);
		c = crc32_byte(c, b);
		if( (i & 1023) == 0 )
			now();
	}
	if( ~c != crc )
		return ST_CRC;
	if( !image_ok(first_word, *(volatile uint32_t *)(APP_ADDR + 4)) )
		return ST_NOT_IMAGE;

	return write_first_word() ? ST_OK : ST_FLASH;
}


/* ---- the bootloader itself (SELF, INSTALL) ---- */

static uint16_t self_buf[BOOT_SIZE / 2];	// the new bootloader, FF past it
static uint32_t self_size;		// 0: WRITE goes to the application
static bool self_ready;			// FINISH checked it


static uint8_t self_begin(uint32_t size)
{
	self_size = 0;
	self_ready = false;
	if (size < 8 || size > BOOT_SIZE || (size & 1))
		return ST_ARGS;
	for (uint16_t &h : self_buf)
		h = 0xffff;
	self_size = size;
	return ST_OK;
}


static uint8_t self_write(uint32_t offset, const uint8_t *data, unsigned n)
{
	if ((offset & 1) || (n & 1) || n == 0 || offset + n > self_size)
		return ST_ARGS;
	self_ready = false;
	for (unsigned i = 0; i < n; i += 2)
		self_buf[(offset + i) / 2] = (uint16_t)(data[i] | data[i + 1] << 8);
	return ST_OK;
}


static uint8_t self_finish(uint32_t size, uint32_t crc)
{
	if (size != self_size)
		return ST_ARGS;
	const uint8_t *b = (const uint8_t *)self_buf;
	uint32_t c = 0xffffffffu;
	for (uint32_t i = 0; i < size; ++i)
		c = crc32_byte(c, b[i]);
	if (~c != crc)
		return ST_CRC;
	// Its vectors: the stack in RAM, the reset handler in the image
	uint32_t sp = get_u32(b), pc = get_u32(b + 4);
	if (!(sp > RAM_START && sp <= RAM_END && (sp & 3) == 0 && (pc & 1) && pc >= BOOT_ADDR
		&& pc < BOOT_ADDR + size))
		return ST_NOT_IMAGE;
	self_ready = true;
	return ST_OK;
}


static void __attribute__((noreturn)) self_install()
{
	// Nothing may run from flash from here on: no interrupts (none are
	// enabled; the receive DMA only writes the RAM ring)
	__asm__ volatile("cpsid i" ::: "memory");
	boot_self_install(self_buf);
}


static uint32_t boot_crc()
{
	uint32_t c = 0xffffffffu;
	for (uint32_t i = 0; i < BOOT_SIZE; ++i) {
		c = crc32_byte(c, *(volatile uint8_t *)(BOOT_ADDR + i));
		if ((i & 1023) == 0)
			now();
	}
	return ~c;
}


/* ---- frames ---- */

/* ---- RS485, USART1 (PA9 TX, PA10 RX): XMODEM, as the stock bootloader
 * takes JK-BMS-MONITOR's update (docs/update.md). Checksum XMODEM, 128-byte
 * blocks: the image linked at APP_ADDR, padded with FF. NAK every 100 ms
 * until a block comes; block 1 starts over (erasing the first page: no
 * valid application until EOT); a repeated block ACKed again (the ACK was
 * lost). EOT: the image checked, its first word written, ACK, then a reset
 * starts it. The firmware gets here on the monitor's write of register
 * 0x1626 (firmware/rs485.cpp). Receive by DMA, channel 5 */

#define RING1 512
static uint8_t ring1[RING1];
static unsigned ring1_rd;

static void uart1_init()
{
	rcc_periph_clock_enable(RCC_USART1);
	gpio_set_mode(GPIOA, GPIO_MODE_OUTPUT_50_MHZ, GPIO_CNF_OUTPUT_ALTFN_PUSHPULL, GPIO_USART1_TX);
	gpio_set(GPIOA, GPIO_USART1_RX);
	gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_PULL_UPDOWN, GPIO_USART1_RX);
	uart_dma(USART1, APB2_HZ, DMA_CHANNEL5, ring1, RING1);
}


static int uart1_get()
{
	unsigned wr = RING1 - DMA_CNDTR(DMA1, DMA_CHANNEL5);
	if (wr == RING1)
		wr = 0;
	if (ring1_rd == wr)
		return -1;
	uint8_t b = ring1[ring1_rd];
	ring1_rd = (ring1_rd + 1) % RING1;
	return b;
}


static void uart1_put(uint8_t b)
{
	usart_send_blocking(USART1, b);
	while (!(USART_SR(USART1) & USART_SR_TC));
}


#define X_SOH 0x01
#define X_EOT 0x04
#define X_ACK 0x06
#define X_NAK 0x15
#define X_CAN 0x18
#define X_BLOCK 128

static struct {
	uint8_t buf[2 + X_BLOCK + 1];	// n, ~n, data, sum
	unsigned got;			// 0: waiting for SOH / EOT
	bool on;			// a transfer started (block 1 taken)
	uint8_t next;			// the block expected (255 wraps to 0)
	uint32_t blocks;		// written so far
	uint32_t last;			// the last byte, ms
	uint32_t nak_at;
	uint32_t done_at;		// EOT taken: the reset due then, 0 none
} x;


/* A whole block: ACK, NAK or CAN */
static uint8_t x_block()
{
	const uint8_t *b = x.buf;
	if ((uint8_t)(b[0] ^ b[1]) != 0xff)
		return X_NAK;
	uint8_t sum = 0;
	for (unsigned i = 0; i < X_BLOCK; ++i)
		sum += b[2 + i];
	if (sum != b[2 + X_BLOCK])
		return X_NAK;
	uint8_t n = b[0];
	if (x.on && n == (uint8_t)(x.next - 1))
		return X_ACK;		// a repeat: the ACK was lost
	if (n == 1 && (!x.on || x.next != 1)) {
		// The start (again): from the first page on. A 1 when 1 is due is
		// block 257, 513, ...: numbers wrap
		self_size = 0;
		self_ready = false;
		erased = 0;
		first_word = 0xffffffffu;
		x.blocks = 0;
		x.next = 1;
		x.on = true;
	}
	if (!x.on || n != x.next)
		return X_CAN;		// out of order: start over
	uint32_t off = x.blocks * X_BLOCK;
	if (erase_to(off + X_BLOCK) != ST_OK || do_write(off, b + 2, X_BLOCK) != ST_OK)
		return X_CAN;
	++x.blocks;
	++x.next;
	return X_ACK;
}


/* EOT: the image complete. ACK or NAK */
static uint8_t x_end()
{
	if (x.done_at)
		return X_ACK;		// the monitor sends three
	if (!x.blocks || !image_ok(first_word, *(volatile uint32_t *)(APP_ADDR + 4)))
		return X_CAN;
	if (!write_first_word())
		return X_CAN;
	x.done_at = now() | 1;
	return X_ACK;
}


/* Every pass of the main loop: true when a block or EOT came (not idle) */
static bool x_poll(uint32_t t)
{
	if (x.done_at && t - x.done_at > 200)
		scb_reset_system();	// the last ACKs are out: start it
	if (x.got && t - x.last > 1000) {
		x.got = 0;		// stopped half way
		uart1_put(X_NAK);
	}
	if (!x.on && !x.got && t - x.nak_at >= 100) {
		x.nak_at = t;
		uart1_put(X_NAK);	// the receiver's go
	}
	bool active = false;
	int c;
	while ((c = uart1_get()) >= 0) {
		uint8_t b = (uint8_t)c;
		x.last = t;
		if (!x.got) {
			if (b == X_SOH)
				x.got = 1;
			else if (b == X_EOT) {
				uint8_t r = x_end();
				if (r == X_CAN)
					x.on = false;	// refused: a new start awaited
				uart1_put(r);
				active = true;
			} else if (b == X_CAN)
				x.on = false;	// the sender gave up
			continue;
		}
		x.buf[x.got++ - 1] = b;
		if (x.got - 1 < sizeof x.buf)
			continue;
		x.got = 0;
		uint8_t r = x_block();
		if (r == X_CAN) {
			x.on = false;
			uart1_put(X_CAN);
			uart1_put(X_CAN);
		} else {
			uart1_put(r);
		}
		active = true;
	}
	return active;
}


static void handle(uint8_t cmd, const uint8_t *p, unsigned n)
{
	switch( cmd ) {
	case CMD_HELLO: {
		uint8_t d[17];
		d[0] = VERSION;
		put_u32(d + 1, APP_ADDR);
		put_u32(d + 5, APP_MAX);
		d[9] = (uint8_t)FLASH_PAGE;
		d[10] = (uint8_t)(FLASH_PAGE >> 8);
		d[11] = app_valid();
		put_u32(d + 12, boot_crc());
		d[16] = why;
		reply(cmd, ST_OK, d, sizeof d);
		break;
	}
	case CMD_ERASE:
		self_size = 0;
		self_ready = false;
		reply(cmd, n == 4 ? do_erase(get_u32(p)) : (uint8_t)ST_ARGS);
		break;
	case CMD_WRITE:
		if( n <= 4 )
			reply(cmd, ST_ARGS);
		else if (self_size)
			reply(cmd, self_write(get_u32(p), p + 4, n - 4), p, 4);
		else
			reply(cmd, do_write(get_u32(p), p + 4, n - 4), p, 4);
		break;
	case CMD_FINISH:
		if (n != 8)
			reply(cmd, ST_ARGS);
		else if (self_size)
			reply(cmd, self_finish(get_u32(p), get_u32(p + 4)));
		else
			reply(cmd, do_finish(get_u32(p), get_u32(p + 4)));
		break;
	case CMD_SELF:
		reply(cmd, n == 4 ? self_begin(get_u32(p)) : (uint8_t)ST_ARGS);
		break;
	case CMD_INSTALL:
		if (!self_ready) {
			reply(cmd, ST_ARGS);
			break;
		}
		reply(cmd, ST_OK);	// waits until it's out
		self_install();
	case CMD_BOOT:
		reply(cmd, ST_OK);
		scb_reset_system();
		break;
	default:
		reply(cmd, ST_UNKNOWN);
		break;
	}
}


/* As the application (rcc_hse_configs[RCC_CLOCK_HSE16_72MHZ]), by its
 * registers: 16 MHz HSE / 2 * 9 = 72 MHz; AHB 72, APB1 36, APB2 72, ADC 12 */

static void clock_72mhz()
{
	RCC_CR |= RCC_CR_HSEON;
	while (!(RCC_CR & RCC_CR_HSERDY));
	RCC_CFGR = RCC_CFGR_PPRE_DIV2 << RCC_CFGR_PPRE1_SHIFT
		| RCC_CFGR_ADCPRE_DIV6 << RCC_CFGR_ADCPRE_SHIFT
		| RCC_CFGR_PLLSRC | RCC_CFGR_PLLXTPRE
		| RCC_CFGR_PLLMUL_PLL_CLK_MUL9 << RCC_CFGR_PLLMUL_SHIFT;
	FLASH_ACR = (FLASH_ACR & ~FLASH_ACR_LATENCY_MASK) | FLASH_ACR_LATENCY_2WS;
	RCC_CR |= RCC_CR_PLLON;
	while (!(RCC_CR & RCC_CR_PLLRDY));
	RCC_CFGR |= RCC_CFGR_SW_SYSCLKSEL_PLLCLK << RCC_CFGR_SW_SHIFT;
	while ((RCC_CFGR & RCC_CFGR_SWS) != RCC_CFGR_SWS_SYSCLKSEL_PLLCLK << RCC_CFGR_SWS_SHIFT);
}


int main()
{
	// Asked for an update, or starts that didn't get far? Reading BKP needs
	// its clock, writing DBP
	rcc_periph_clock_enable(RCC_PWR);
	rcc_periph_clock_enable(RCC_BKP);
	uint16_t dr1 = BKP_DR1;
	unsigned fails = (dr1 & ~BOOT_COUNT_MASK) == BOOT_COUNT_TAG ? dr1 & BOOT_COUNT_MASK : 0;

	// now(): 1 ms on the 8 MHz HSI as reset left it
	systick_set_clocksource(STK_CSR_CLKSOURCE_AHB);
	systick_set_reload(8000 - 1);
	systick_counter_enable();

	// A stock V21 application asks its bootloader with 0x5aa5 in the 8 KB's
	// last page (update.h): the monitor's update works from it too
	const uint32_t stock_flag = BOOT_ADDR + BOOT_SIZE - FLASH_PAGE;
	bool stock_asked = *(volatile uint16_t *)stock_flag == 0x5aa5;
	if (stock_asked) {
		flash_open();
		flash_page(stock_flag);
		flash_close();
	}

	if (dr1 == UPDATE_FLAG || stock_asked)
		why = WHY_ASKED;
	else if (!app_valid())
		why = WHY_NO_APP;
	else if (fails >= RESCUE_AFTER)
		why = WHY_RESCUE;
	else if (button_rescue())
		why = WHY_BUTTON;
	else {
		set_dr1((uint16_t)(BOOT_COUNT_TAG | (fails + 1)));
		// Leave the rest as reset left it: the application sets its own
		STK_CSR = 0;
		rcc_periph_clock_disable(RCC_GPIOA);
		rcc_periph_clock_disable(RCC_BKP);
		rcc_periph_clock_disable(RCC_PWR);
		watchdog_start();
		start_app();
	}

	// Keep the power on (the button only powers the board while pressed)
	power_hold();
	// Once: a reset from here on starts the application, counting from 0
	set_dr1(0);
	watchdog_start();
	if (why == WHY_RESCUE) {
		beep(100);
		wait_ms(100);
		beep(100);
	}

	clock_72mhz();
	// Restarted, not only reloaded: QEMU keeps the clock it had when the
	// counter started (the hardware doesn't care)
	systick_counter_disable();
	systick_set_clocksource(STK_CSR_CLKSOURCE_AHB);
	systick_set_reload(72000 - 1);
	systick_clear();
	systick_counter_enable();
	uart_init();
	uart1_init();

	static const char *const whys[] = { "asked", "no application", "rescue", "button" };
	static const char hello[] = "\r\nJK BMS bootloader: update mode (";
	uart_put((const uint8_t *)hello, sizeof hello - 1);
	uart_put((const uint8_t *)whys[why], strlen(whys[why]));
	uart_put((const uint8_t *)")\r\n", 3);

	static uint8_t buf[MAX_PAYLOAD];
	enum { WAIT_B1, WAIT_7E, CMD, LEN, DATA, CRC_LO, CRC_HI } st = WAIT_B1;
	uint8_t cmd = 0;
	unsigned len = 0, got = 0;
	uint16_t crc_rx = 0;
	uint32_t last_byte = now(), last_frame = now();

	for( ;; ) {
		uint32_t t = now();
		if( st != WAIT_B1 && t - last_byte > 500 )
			st = WAIT_B1;	// a frame that stopped half way
		if( t - last_frame > (app_valid() ? IDLE_APP_MS : IDLE_POWER_MS) ) {
			if( app_valid() )
				scb_reset_system();
			power_release();
			last_frame = t;
		}

		if (x_poll(t))
			last_frame = t;

		int c = uart_get();
		if( c < 0 )
			continue;
		uint8_t b = (uint8_t)c;
		last_byte = t;

		switch( st ) {
		case WAIT_B1:
			if( b == 0xb1 )
				st = WAIT_7E;
			break;
		case WAIT_7E:
			st = b == 0x7e ? CMD : b == 0xb1 ? WAIT_7E : WAIT_B1;
			break;
		case CMD:
			cmd = b;
			st = LEN;
			break;
		case LEN:
			len = b;
			got = 0;
			st = len > MAX_PAYLOAD ? WAIT_B1 : len ? DATA : CRC_LO;
			break;
		case DATA:
			buf[got++] = b;
			if( got == len )
				st = CRC_LO;
			break;
		case CRC_LO:
			crc_rx = b;
			st = CRC_HI;
			break;
		case CRC_HI: {
			crc_rx |= (uint16_t)(b << 8);
			uint8_t h[2] = { cmd, (uint8_t)len };
			uint16_t c16 = crc16(crc16(0xffff, h, 2), buf, len);
			st = WAIT_B1;
			if( c16 != crc_rx )
				break;	// no reply: the host retries
			last_frame = now();
			handle(cmd, buf, len);
			break;
		}
		}
	}
}
