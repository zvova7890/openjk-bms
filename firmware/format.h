#ifndef FORMAT_H
#define FORMAT_H

#include <stdarg.h>
#include <stddef.h>

/*
 * printf formatting into a buffer through svsprintf (printf/printf.c),
 * without newlib's stdio. Always zero terminated, cut at size - 1.
 * Returns the length written.
 */
size_t vformat(char *buf, size_t size, const char *fmt, va_list args);
size_t format(char *buf, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

#endif
