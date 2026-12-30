#ifndef CHIP_H
#define CHIP_H

/*
 * The MCU's memory (make MCU=<name>): where flash and RAM start and how big
 * they are. update.h builds the flash layout on it
 * (bootloader, application, factory calibration page), and the linker
 * scripts are made from that (Makefile: the bin/ .ld files). Plain numbers only, no
 * includes and no "u" suffixes: the linker script reads these too.
 *
 * STM32F103C8T6 that has 128K: the chip reports 64K (forced, as the
 * original uses it). 1K pages up to 128K; parts above 128K have 2K pages.
 */
#define CHIP_FLASH_BASE 0x08000000
#define CHIP_FLASH_SIZE (128 * 1024)
#define CHIP_FLASH_PAGE 1024
#define CHIP_RAM_BASE   0x20000000
#define CHIP_RAM_SIZE   (20 * 1024)

#endif
