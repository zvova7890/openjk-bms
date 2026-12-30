#ifndef CHIP_H
#define CHIP_H

/*
 * The MCU's memory (make MCU=<name>): where flash and RAM start and how big
 * they are. update.h builds the flash layout on it
 * (bootloader, application, factory calibration page), and the linker
 * scripts are made from that (Makefile: the bin/ .ld files). Plain numbers only, no
 * includes and no "u" suffixes: the linker script reads these too.
 *
 * HK32F103CBT6A (Hangshun, the V21H 100 A board): Cortex-M3, STM32F103
 * compatible. 128K flash in 1K pages, 20K RAM. Only run in QEMU
 * (docs/qemu.md, jk-b1a8s10p-20k), never on the chip.
 */
#define CHIP_FLASH_BASE 0x08000000
#define CHIP_FLASH_SIZE (128 * 1024)
#define CHIP_FLASH_PAGE 1024
#define CHIP_RAM_BASE   0x20000000
#define CHIP_RAM_SIZE   (20 * 1024)

#endif
