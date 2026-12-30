#ifndef SELF_INSTALL_H
#define SELF_INSTALL_H

#include <stdint.h>

#include "../firmware/update.h"

/* The bootloader's own flash: BOOT_ADDR, BOOT_SIZE (update.h) */

/*
 * Writes src (BOOT_SIZE bytes, FF past the image) over the bootloader and
 * resets. Runs from RAM (.ramtext, copied with .data at every reset): the
 * bootloader's pages are erased under it. Calls nothing, registers only
 * (make ramcheck: no branch out of it). Erases, writes, reads back, all
 * again up to 3 times. Interrupts off before the call. Per chip:
 * self_install.cpp
 */
extern "C" __attribute__((long_call, noreturn)) void boot_self_install(const uint16_t *src);

#endif
