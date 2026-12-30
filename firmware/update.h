#ifndef UPDATE_H
#define UPDATE_H

/*
 * Firmware update over Bluetooth (docs/update.md). Shared by the
 * application and the bootloader (bootloader/), keep it free of FreeRTOS.
 *
 * Flash, as the original: bootloader 0x08000000..0x08001fff (8 KB), the
 * application from 0x08002000. The application asks for an update by
 * setting UPDATE_FLAG in backup register 1 and resetting; the bootloader
 * then stays in update mode instead of starting the application.
 */

#include "chip.h"	/* the MCU's (make MCU=): flash and RAM sizes */

/* No "u" suffixes: the linker scripts are made from these (Makefile) */
#define FLASH_BASE_ADDR CHIP_FLASH_BASE
#define FLASH_TOTAL     CHIP_FLASH_SIZE
#define FLASH_PAGE      CHIP_FLASH_PAGE
/* The bootloader at the start, as the original's: 8 KB */
#define BOOT_ADDR       FLASH_BASE_ADDR
#define BOOT_SIZE       0x2000
/* The bootloader's code stays in the first 6 KB: stock V21 applications
 * keep data in the last two pages, 0x08001800 and 0x08001c00 (the update
 * flag), and erase them. A stock application started by this bootloader
 * would otherwise erase the bootloader's end (bootloader.ld.in) */
#define BOOT_CODE_MAX   0x1800
#define APP_ADDR        (BOOT_ADDR + BOOT_SIZE)
/* The last page: factory calibration (calib.cpp), kept by updates */
#define FACTORY_ADDR    (FLASH_BASE_ADDR + FLASH_TOTAL - FLASH_PAGE)
#define APP_MAX         (FACTORY_ADDR - APP_ADDR)

#define RAM_START CHIP_RAM_BASE
#define RAM_END   (RAM_START + CHIP_RAM_SIZE)

/* BKP_DR1: survives a system reset (not a power loss) */
#define UPDATE_FLAG 0x5aa5u

/*
 * Rescue (docs/update.md, "Recovery"). BKP_DR1 also counts the starts
 * that didn't get far: BOOT_COUNT_TAG | n. The bootloader adds one before
 * each start of the application, the application clears it after running
 * BOOT_OK_S (watchdog.cpp) and before a reset it means. With RESCUE_AFTER
 * of them in a row (watchdog resets, faults, a hang the watchdog ends) the
 * bootloader stays in update mode for RESCUE_MS instead, then tries the
 * application again. The bootloader starts the watchdog before the
 * application, at BOOT_WATCHDOG_MS: the application feeds it from its
 * first pass and sets its own period later (watchdog.h).
 */
#define BOOT_COUNT_TAG   0xb000u
#define BOOT_COUNT_MASK  0x00ffu
#define RESCUE_AFTER     3
#define RESCUE_MS        60000
#define BOOT_OK_S        60
/* IWDG prescaler 256, reload 4095: 26 s at the LSI's 40 kHz (17..35 s) */
#define BOOT_WATCHDOG_MS 26000

/* Button held this long while the bootloader starts: update mode */
#define BUTTON_RESCUE_MS 3000

#ifdef __cplusplus
/* Application side: flag it and reset into the bootloader. Doesn't return */
__attribute__((noreturn)) void update_enter();
/* The start went well, or a reset that's meant: no count towards rescue */
void boot_count_clear();
/* At start-up, with the stock bootloader installed: its update flag
 * cleared, as the stock application does (update.cpp) */
void update_stock_flag_clear();
#endif

#endif
