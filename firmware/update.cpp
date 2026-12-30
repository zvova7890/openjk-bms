#include <libopencm3/cm3/scb.h>
#include <libopencm3/stm32/f1/bkp.h>
#include <libopencm3/stm32/flash.h>
#include <libopencm3/stm32/pwr.h>
#include <libopencm3/stm32/rcc.h>

#include <FreeRTOS.h>
#include <task.h>

#include "log.h"
#include "update.h"

void boot_count_clear()
{
	rcc_periph_clock_enable(RCC_PWR);
	rcc_periph_clock_enable(RCC_BKP);
	if ((BKP_DR1 & ~BOOT_COUNT_MASK) != BOOT_COUNT_TAG)
		return;
	pwr_disable_backup_domain_write_protect();
	BKP_DR1 = 0;
	pwr_enable_backup_domain_write_protect();
}


/* The stock bootloader ("JKBMS M3 bootloader V2.0.8" on V21) stays in
 * update mode, for the monitor's XMODEM, while 0x5aa5 is at 0x08001c00,
 * the last page of its 8 KB: it only reads it. The stock application sets
 * it for an update and erases the page at start-up (V21.02 0x08005454,
 * called from 0x0800ef12 and 0x0800b076). This firmware does the same when that
 * bootloader is the one installed (flashed over stock with it left) */
#define STOCK_FLAG_ADDR (BOOT_ADDR + BOOT_SIZE - FLASH_PAGE)
#define STOCK_FLAG      0x5aa5u

static bool stock_bootloader()
{
	static const char banner[] = "JKBMS ";	// this one says "JK BMS"
	const char *p = (const char *)BOOT_ADDR;
	for (uint32_t i = 0; i + sizeof banner - 1 < STOCK_FLAG_ADDR - BOOT_ADDR; ++i) {
		uint32_t k = 0;
		while (k < sizeof banner - 1 && p[i + k] == banner[k])
			++k;
		if (k == sizeof banner - 1)
			return true;
	}
	return false;
}


/* The page is the flag alone: 0x5aa5 (or value), then FF */
static bool flag_page(uint16_t value)
{
	const volatile uint16_t *w = (const volatile uint16_t *)STOCK_FLAG_ADDR;
	if (w[0] != value)
		return false;
	for (uint32_t i = 1; i < FLASH_PAGE / 2; ++i)
		if (w[i] != 0xffff)
			return false;
	return true;
}


void update_stock_flag_clear()
{
	if (!flag_page(STOCK_FLAG) || !stock_bootloader())
		return;
	flash_unlock();
	flash_erase_page(STOCK_FLAG_ADDR);
	flash_lock();
	log_printf("update: the stock bootloader's update flag cleared");
}


static void stock_flag_set()
{
	if (!stock_bootloader() || !(flag_page(0xffff) || flag_page(STOCK_FLAG)))
		return;
	flash_unlock();
	if (!flag_page(0xffff))
		flash_erase_page(STOCK_FLAG_ADDR);
	flash_program_half_word(STOCK_FLAG_ADDR, STOCK_FLAG);
	flash_lock();
}


__attribute__((noreturn))
void update_enter()
{
	log_printf("update: into the bootloader");
	// Let the reply and the log line out
	vTaskDelay(pdMS_TO_TICKS(100));

	rcc_periph_clock_enable(RCC_PWR);
	rcc_periph_clock_enable(RCC_BKP);
	pwr_disable_backup_domain_write_protect();
	BKP_DR1 = UPDATE_FLAG;
	pwr_enable_backup_domain_write_protect();
	stock_flag_set();	// with the stock bootloader: its flag instead

	scb_reset_system();
}
