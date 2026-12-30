#include <stdlib.h>
#include <string.h>

#include <FreeRTOS.h>
#include <task.h>

#include "console.h"
#include "eeprom.h"
#include "log.h"
#include "protect.h"
#include "softi2c.h"

/* 24C16: 2 KB, 8 blocks of 256 at I2C 0x50..0x57. Another device answers
 * at 0x58..0x5F, not part of it */
#define EE_FIRST  0x50
#define EE_BLOCKS 8
#define BLOCK     256
#define LINE      32

/* Cheap fingerprint per block, to find aliasing */
static uint32_t sums[EE_BLOCKS];


static uint32_t fingerprint(const uint8_t *p, int n)
{
	uint32_t h = 2166136261u;	// FNV-1a
	for( int i = 0; i < n; ++i )
		h = (h ^ p[i]) * 16777619u;
	return h;
}


bool eeprom_read(uint16_t addr, uint8_t *buf, int n)
{
	rcc_periph_clock_enable(RCC_GPIOB);
	dwt_enable_cycle_counter();

	Pin scl = { GPIOB, GPIO6, "PB6" };
	Pin sda = { GPIOB, GPIO7, "PB7" };
	SoftI2c bus(scl, sda);
	bus.open();
	bool ok = true;
	while( ok && n > 0 ) {
		// Not across a 256 byte block: each has its own I2C address
		int chunk = 256 - (addr & 0xff);
		if( chunk > n )
			chunk = n;
		if( chunk > LINE )
			chunk = LINE;
		ok = bus.read(EE_FIRST + (addr >> 8), addr & 0xff, buf, chunk);
		addr += chunk;
		buf += chunk;
		n -= chunk;
	}
	bus.close();
	return ok;
}


bool eeprom_write(uint16_t addr, const uint8_t *buf, int n)
{
#if READONLY
	// Read-only build (Makefile): the EEPROM is never written. Refused
	// writes are logged, the first few one by one, then every 100th
	(void)buf;
	static uint32_t refused;
	if (++refused <= 8 || refused % 100 == 0)
		log_printf("eeprom: write refused, read-only build (0x%03x, %d bytes; %lu so far)",
			addr, n, (unsigned long)refused);
	return false;
#else
	rcc_periph_clock_enable(RCC_GPIOB);
	dwt_enable_cycle_counter();

	Pin scl = { GPIOB, GPIO6, "PB6" };
	Pin sda = { GPIOB, GPIO7, "PB7" };
	SoftI2c bus(scl, sda);
	bus.open();
	bool ok = true;
	for( int i = 0; ok && i < n; ++i, ++addr ) {
		ok = bus.write(EE_FIRST + (addr >> 8), addr & 0xff, buf + i, 1);
		// Write cycle: up to 5 ms (24Cxx), no acknowledge while busy
		bool busy = true, error;
		for( int t = 0; ok && busy && t < 20; ++t ) {
			vTaskDelay(pdMS_TO_TICKS(1));
			busy = !bus.probe(EE_FIRST + (addr >> 8), error);
		}
		ok = ok && !busy;
	}
	bus.close();
	return ok;
#endif
}


/* Settings words: offset 1, the original's config block is 0x124 bytes */
#define SETTINGS_WORDS (0x124 / 4)

bool eeprom_setting_read(int index, uint32_t def, uint32_t min, uint32_t max, bool is_signed,
	uint32_t &v)
{
	uint8_t b[4];
	if( !eeprom_read(1 + index * 4, b, sizeof b) )
		return false;
	uint32_t w = b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
	bool ok = is_signed ? (int32_t)w >= (int32_t)min && (int32_t)w <= (int32_t)max
		: w >= min && w <= max;
	v = ok ? w : def;
	return true;
}


uint32_t eeprom_setting(int index, uint32_t def, uint32_t min, uint32_t max, bool is_signed)
{
	uint32_t v;
	return eeprom_setting_read(index, def, min, max, is_signed, v) ? v : def;
}


static bool setting_read(int index, uint32_t &v)
{
	uint8_t b[4];
	if( !eeprom_read(1 + index * 4, b, sizeof b) )
		return false;
	v = b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
	return true;
}


static void settings_command(int argc, char **argv)
{
	char *end;
	long index = strtol(argv[2], &end, 0);
	if( *end || index < 0 || index >= SETTINGS_WORDS ) {
		console_printf("eeprom: index 0..%d\r\n", SETTINGS_WORDS - 1);
		return;
	}
	uint32_t old;
	if( !setting_read(index, old) ) {
		console_printf("eeprom: no answer\r\n");
		return;
	}
	if( argc == 3 ) {
		console_printf("setting %ld (0x%03lx) = %lu\r\n", index, 1 + index * 4, (unsigned long)old);
		return;
	}

	uint32_t v = strtoul(argv[3], &end, 0);
	if( *end ) {
		console_printf("eeprom: bad value\r\n");
		return;
	}
	uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
	uint32_t now = 0;
	bool ok = eeprom_write(1 + index * 4, b, sizeof b) && setting_read(index, now) && now == v;
	console_printf("setting %ld: %lu -> %lu, %s\r\n", index, (unsigned long)old,
		(unsigned long)now, ok ? "written" : "FAILED");
	log_printf("eeprom: setting %ld %lu -> %lu%s", index, (unsigned long)old,
		(unsigned long)now, ok ? "" : ", failed");
}


/* Raw bytes (tools/eeprom-restore.py): at most WRITE_MAX, within
 * 0..EE_SIZE - 1, read back. One line "EW <addr> ok" or "EW <addr> fail
 * <why>" */
#define WRITE_MAX 16
#define EE_SIZE   0x800

static int hex_digit(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}


static void write_command(const char *a, const char *hex)
{
	char *end;
	unsigned long addr = strtoul(a, &end, 16);
	size_t len = strlen(hex);
	uint8_t b[WRITE_MAX], back[WRITE_MAX];
	int n = (int)(len / 2);
	const char *why = nullptr;
	if (*end || !*a)
		why = "address";
	else if (!len || len % 2 || n > WRITE_MAX)
		why = "length";
	else if (addr + n > EE_SIZE)
		why = "range";
	for (int k = 0; !why && k < n; ++k) {
		int h = hex_digit(hex[k * 2]), l = hex_digit(hex[k * 2 + 1]);
		if (h < 0 || l < 0)
			why = "hex";
		b[k] = (uint8_t)(h << 4 | l);
	}
	if (!why && !eeprom_write((uint16_t)addr, b, n))
		why = "write";
	if (!why && (!eeprom_read((uint16_t)addr, back, n) || memcmp(b, back, n)))
		why = "read back";
	if (why)
		console_printf("EW %04lx fail %s\r\n", addr, why);
	else
		console_printf("EW %04lx ok\r\n", addr);
}


void eeprom_command(int argc, char **argv)
{
	static const char hex[] = "0123456789abcdef";

#if READONLY
	if ((argc == 4 && !strcmp(argv[1], "set")) || (argc == 4 && !strcmp(argv[1], "write"))) {
		console_printf("eeprom: read-only build, nothing written\r\n");
		return;
	}
#endif
	if( (argc == 3 && !strcmp(argv[1], "get")) || (argc == 4 && !strcmp(argv[1], "set")) ) {
		settings_command(argc, argv);
		// Protection reads the settings again now, as after an app write
		if (argv[1][0] == 's')
			protect_reload();
		return;
	}
	if (argc == 4 && !strcmp(argv[1], "write")) {
		write_command(argv[2], argv[3]);
		return;
	}
	if( argc != 1 ) {
		console_printf("eeprom | eeprom get <index> | eeprom set <index> <value> | "
			"eeprom write <addr> <hex>\r\n");
		return;
	}

	rcc_periph_clock_enable(RCC_GPIOB);
	dwt_enable_cycle_counter();

	Pin scl = { GPIOB, GPIO6, "PB6" };
	Pin sda = { GPIOB, GPIO7, "PB7" };
	SoftI2c bus(scl, sda);
	bus.open();

	static_assert(BLOCK <= CONSOLE_SCRATCH);
	uint8_t *block = (uint8_t *)console_scratch;
	bool empty[EE_BLOCKS] = {};
	int failed = 0;

	for( int b = 0; b < EE_BLOCKS; ++b ) {
		// In pieces: a page read wraps at the block end anyway
		bool ok = true;
		for( int off = 0; off < BLOCK && ok; off += LINE )
			ok = bus.read(EE_FIRST + b, off, block + off, LINE);
		if( !ok ) {
			console_printf("EE block 0x%02x: no answer\r\n", EE_FIRST + b);
			++failed;
			sums[b] = 0;
			continue;
		}

		sums[b] = fingerprint(block, BLOCK);
		empty[b] = true;
		for( int i = 0; i < BLOCK; ++i )
			empty[b] &= block[i] == 0xff;

		for( int off = 0; off < BLOCK; off += LINE ) {
			char line[LINE * 2 + 1];
			for( int i = 0; i < LINE; ++i ) {
				line[i * 2] = hex[block[off + i] >> 4];
				line[i * 2 + 1] = hex[block[off + i] & 15];
			}
			line[LINE * 2] = 0;
			console_printf("EE %04x %s\r\n", b * BLOCK + off, line);
		}
		// Give the Bluetooth link time to drain
		vTaskDelay(pdMS_TO_TICKS(50));
	}
	bus.close();

	console_printf("EE end\r\n");
	for( int b = 0; b < EE_BLOCKS; ++b ) {
		if( empty[b] ) {
			console_printf("block 0x%02x: empty (all ff)\r\n", EE_FIRST + b);
			continue;
		}
		for( int a = 0; a < b; ++a ) {
			if( sums[a] && sums[a] == sums[b] && !empty[a] ) {
				console_printf("block 0x%02x: same as 0x%02x\r\n", EE_FIRST + b, EE_FIRST + a);
				break;
			}
		}
	}
	log_printf("eeprom: dumped %d blocks, %d failed", EE_BLOCKS - failed, failed);
}
