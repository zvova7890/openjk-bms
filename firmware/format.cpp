#include "format.h"
#include "printf/printf.h"

struct Sink
{
	char *buf;
	size_t size;
	size_t len;
};


static unsigned int put(char c, void *user)
{
	Sink *s = (Sink *)user;
	if( s->len + 1 >= s->size )
		return 0;
	s->buf[s->len++] = c;
	return 1;
}


size_t vformat(char *buf, size_t size, const char *fmt, va_list args)
{
	if( !size )
		return 0;

	Sink s = { buf, size, 0 };
	svsprintf(put, &s, fmt, args);
	buf[s.len] = 0;
	return s.len;
}


size_t format(char *buf, size_t size, const char *fmt, ...)
{
	va_list args;
	va_start(args, fmt);
	size_t n = vformat(buf, size, fmt, args);
	va_end(args);
	return n;
}
