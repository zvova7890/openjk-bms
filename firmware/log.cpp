#include <stdarg.h>

#include <FreeRTOS.h>
#include <task.h>

#include "ble_uart.h"
#include "board.h"
#include "log.h"
#include "printf/printf.h"

/* The log's history (console log), board.h */
#ifndef BOARD_LOG_RING
#define BOARD_LOG_RING 4096
#endif
#define RING_SIZE BOARD_LOG_RING
#define LINE_MAX 128

static char ring[RING_SIZE];
static size_t ring_head;	// next write position
static size_t ring_used;
static volatile bool live;


void log_set_live(bool on)
{
	live = on;
}


bool log_live()
{
	return live;
}


/* Where a line goes: counted first (ring false), then into its place */
struct LineOut
{
	size_t pos, left;
	bool ring;
};


static unsigned int put(char c, void *user)
{
	LineOut *o = (LineOut *)user;
	if (!o->left)
		return 0;
	if (o->ring)
		ring[o->pos] = c;
	o->pos = (o->pos + 1) % RING_SIZE;
	--o->left;
	return 1;
}


static void stamp(LineOut *o, const char *fmt, ...)
{
	va_list args;
	va_start(args, fmt);
	svsprintf(put, o, fmt, args);
	va_end(args);
}


static void print(LineOut *o, TickType_t t, const char *fmt, va_list args)
{
	stamp(o, "[%5lu.%03lu] ", (unsigned long)(t / configTICK_RATE_HZ), (unsigned long)(t % configTICK_RATE_HZ));
	svsprintf(put, o, fmt, args);
}


/* No line buffer on the caller's stack: formatted twice, first for the
 * length, then straight into the ring, in the place reserved for it */
void log_printf(const char *fmt, ...)
{
	TickType_t t = xTaskGetTickCount();
	va_list args;

	LineOut o = { 0, LINE_MAX - 2, false };
	va_start(args, fmt);
	print(&o, t, fmt, args);
	va_end(args);
	size_t n = LINE_MAX - 2 - o.left;

	taskENTER_CRITICAL();
	size_t start = ring_head;
	ring_head = (ring_head + n + 2) % RING_SIZE;
	ring_used = ring_used + n + 2 > RING_SIZE ? RING_SIZE : ring_used + n + 2;
	taskEXIT_CRITICAL();

	o = { start, n, true };
	va_start(args, fmt);
	print(&o, t, fmt, args);
	va_end(args);
	while (o.left)		// an argument changed in between: shorter now
		put(' ', &o);
	o.left = 2;
	put('\r', &o);
	put('\n', &o);

	if (live) {
		n += 2;
		size_t first = n < RING_SIZE - start ? n : RING_SIZE - start;
		ble_uart_write((const uint8_t *)ring + start, first);
		if (n > first)
			ble_uart_write((const uint8_t *)ring, n - first);
	}
}


void log_dump()
{
	taskENTER_CRITICAL();
	size_t pos = (ring_head + RING_SIZE - ring_used) % RING_SIZE;
	size_t left = ring_used;
	taskEXIT_CRITICAL();

	// Lines logged meanwhile may overwrite the oldest part, that's fine
	char chunk[64];
	while( left ) {
		size_t n = left < sizeof(chunk) ? left : sizeof(chunk);
		taskENTER_CRITICAL();
		for( size_t i = 0; i < n; ++i )
			chunk[i] = ring[(pos + i) % RING_SIZE];
		taskEXIT_CRITICAL();

		ble_uart_write((const uint8_t *)chunk, n);
		pos = (pos + n) % RING_SIZE;
		left -= n;
	}
}
