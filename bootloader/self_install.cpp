/*
 * The bootloader rewriting itself (self_install.h), per chip: the flash
 * layout and its registers differ (an F4 erases sectors by number, 16 KB
 * for the first ones, with other bits in FLASH_CR / FLASH_SR).
 */

#include <stdint.h>

#include <libopencm3/cm3/scb.h>
#include <libopencm3/stm32/flash.h>

#include "self_install.h"

#if defined(STM32F1)

/* 1 KB pages; erase by page address (FLASH_AR), program by half-word */
extern "C" __attribute__((section(".ramtext"), noinline, noreturn, used))
void boot_self_install(const uint16_t *src)
{
	volatile uint16_t *dst = (volatile uint16_t *)BOOT_ADDR;
	const uint32_t n = BOOT_SIZE / 2;
	for (int attempt = 0; attempt < 3; ++attempt) {
		if (FLASH_CR & FLASH_CR_LOCK) {
			FLASH_KEYR = FLASH_KEYR_KEY1;
			FLASH_KEYR = FLASH_KEYR_KEY2;
		}
		for (uint32_t a = BOOT_ADDR; a < BOOT_ADDR + BOOT_SIZE; a += FLASH_PAGE) {
			FLASH_CR = FLASH_CR_PER;
			FLASH_AR = a;
			FLASH_CR = FLASH_CR_PER | FLASH_CR_STRT;
			while (FLASH_SR & FLASH_SR_BSY);
		}
		FLASH_SR = FLASH_SR_EOP | FLASH_SR_PGERR | FLASH_SR_WRPRTERR;
		FLASH_CR = FLASH_CR_PG;
		for (uint32_t i = 0; i < n; ++i) {
			if (src[i] == 0xffff || dst[i] == src[i])
				continue;
			dst[i] = src[i];
			while (FLASH_SR & FLASH_SR_BSY);
		}
		FLASH_CR = FLASH_CR_LOCK;
		bool ok = true;
		for (uint32_t i = 0; i < n; ++i)
			if (dst[i] != src[i])
				ok = false;
		if (ok)
			break;
	}
	SCB_AIRCR = SCB_AIRCR_VECTKEY | SCB_AIRCR_SYSRESETREQ;
	for (;;);
}

#else
#error "boot_self_install: STM32F1 only (flash layout and registers)"
#endif
