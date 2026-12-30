#ifndef CHIP_H
#define CHIP_H

/*
 * The MCU's memory (make MCU=<name>): where flash and RAM start and how big
 * they are. update.h builds the flash layout on it
 * (bootloader, application, factory calibration page), and the linker
 * scripts are made from that (Makefile: the bin/ .ld files). Plain numbers only, no
 * includes and no "u" suffixes: the linker script reads these too.
 *
 * Geehy APM32F402CBT6: Cortex-M4F, pin and peripheral compatible with the
 * STM32F103 (its user manual V1.1: same RCC, GPIO, USART, DMA, flash
 * controller). 128K flash in 1K pages, 32K RAM. Built as Cortex-M3 code,
 * the FPU unused.
 */
#define CHIP_FLASH_BASE 0x08000000
#define CHIP_FLASH_SIZE (128 * 1024)
#define CHIP_FLASH_PAGE 1024
#define CHIP_RAM_BASE   0x20000000
#define CHIP_RAM_SIZE   (32 * 1024)

#endif
