#include <string.h>

#include <libopencm3/cm3/dwt.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>

#include "console.h"
#include "format.h"
#include "i2cscan.h"
#include "softi2c.h"
#include "log.h"

static bool parse_pin(const char *s, Pin &p)
{
	if( (s[0] != 'P' && s[0] != 'p') || !s[1] || !s[2] )
		return false;

	char port = s[1] & ~0x20;	// upper case
	int n = 0;
	for( const char *c = s + 2; *c; ++c ) {
		if( *c < '0' || *c > '9' )
			return false;
		n = n * 10 + (*c - '0');
	}
	if( n > 15 )
		return false;

	switch( port ) {
	case 'A': p.port = GPIOA; break;
	case 'B': p.port = GPIOB; break;
	case 'C': p.port = GPIOC; break;
	default: return false;
	}
	p.bit = 1 << n;
	p.name[0] = 'P';
	p.name[1] = port;
	p.name[2] = n >= 10 ? '1' : '0' + n;
	p.name[3] = n >= 10 ? '0' + n - 10 : 0;
	p.name[4] = 0;
	return true;
}


/* Pins with a known job: driving them could disturb something */
static const char *pin_in_use(const Pin &p)
{
	struct Used { uint32_t port; uint16_t bits; const char *what; };
	static const Used used[] = {
		{ GPIOA, GPIO13 | GPIO14, "SWD" },
		{ GPIOA, GPIO2 | GPIO3, "Bluetooth UART" },
		{ GPIOA, GPIO15, "buzzer" },
		{ GPIOA, GPIO1, "button" },
		{ GPIOB, GPIO12 | GPIO13 | GPIO14 | GPIO15, "74HC595 (power hold)" },
		{ GPIOA, GPIO12, "charge MOSFETs" },
		{ GPIOB, GPIO5, "discharge MOSFETs" },
		{ GPIOA, GPIO7 | GPIO8, "balancer PWM" },
		{ GPIOC, GPIO15, "heater" },
	};
	for( const Used &u : used )
		if( u.port == p.port && (u.bits & p.bit) )
			return u.what;
	return nullptr;
}


static void scan_bus(const Pin &scl, const Pin &sda)
{
	const Pin *pins[] = { &scl, &sda };
	for( const Pin *p : pins ) {
		if( const char *what = pin_in_use(*p) ) {
			console_printf("%s is in use (%s), not touching it\r\n", p->name, what);
			return;
		}
	}

	console_printf("SCL %s, SDA %s: ", scl.name, sda.name);

	SoftI2c bus(scl, sda);
	bus.open();

	if( !bus.scl_level() || !bus.sda_level() ) {
		console_printf("idle SCL %d SDA %d, a line is low: no pull-up or not I2C\r\n",
			bus.scl_level(), bus.sda_level());
		bus.close();
		return;
	}

	char found[128];
	size_t len = 0;
	int count = 0, errors = 0;
	found[0] = 0;

	// 0x00..0x07 and 0x78..0x7f are reserved
	for( uint8_t addr = 0x08; addr < 0x78; ++addr ) {
		bool error;
		if( bus.probe(addr, error) ) {
			++count;
			len += format(found + len, sizeof(found) - len, " 0x%02x", addr);
		}
		errors += error;
	}
	bus.close();

	if( errors )
		console_printf("SCL held low by something (%d times), not a free I2C bus\r\n", errors);
	else if( count > 100 )
		console_printf("every address answers: SDA stuck low, not I2C\r\n");
	else if( count )
		console_printf("%d device(s):%s\r\n", count, found);
	else
		console_printf("nothing\r\n");

	if( count && count <= 100 )
		log_printf("i2cscan: SCL %s SDA %s:%s", scl.name, sda.name, found);
}


/* pin <name> <0|1|in|up|down>: drives or releases one free pin, reads it back */
void pin_command(int argc, char **argv)
{
	Pin p;
	if( argc < 2 || !parse_pin(argv[1], p) ) {
		console_printf("pin <PA0..PC15> [0|1|in|up|down]\r\n");
		return;
	}
	if( const char *what = pin_in_use(p) ) {
		console_printf("%s is in use (%s)\r\n", p.name, what);
		return;
	}
	rcc_periph_clock_enable(RCC_GPIOA);
	rcc_periph_clock_enable(RCC_GPIOB);
	rcc_periph_clock_enable(RCC_GPIOC);

	if( argc > 2 ) {
		const char *m = argv[2];
		if( !strcmp(m, "0") || !strcmp(m, "1") ) {
			if( m[0] == '1' )
				gpio_set(p.port, p.bit);
			else
				gpio_clear(p.port, p.bit);
			gpio_set_mode(p.port, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, p.bit);
		} else if( !strcmp(m, "in") ) {
			gpio_set_mode(p.port, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, p.bit);
		} else if( !strcmp(m, "up") || !strcmp(m, "down") ) {
			if( m[0] == 'u' )
				gpio_set(p.port, p.bit);
			else
				gpio_clear(p.port, p.bit);
			gpio_set_mode(p.port, GPIO_MODE_INPUT, GPIO_CNF_INPUT_PULL_UPDOWN, p.bit);
		} else {
			console_printf("mode 0, 1, in, up or down\r\n");
			return;
		}
		log_printf("pin: %s %s", p.name, m);
	}
	console_printf("%s reads %d\r\n", p.name, gpio_get(p.port, p.bit) ? 1 : 0);
}


void i2cscan_command(int argc, char **argv)
{
	dwt_enable_cycle_counter();
	rcc_periph_clock_enable(RCC_GPIOA);
	rcc_periph_clock_enable(RCC_GPIOB);
	rcc_periph_clock_enable(RCC_GPIOC);

	if( argc == 3 ) {
		Pin scl, sda;
		if( !parse_pin(argv[1], scl) || !parse_pin(argv[2], sda) || (scl.bit == sda.bit && scl.port == sda.port) ) {
			console_printf("i2cscan <scl> <sda>, e.g. i2cscan PB6 PB7\r\n");
			return;
		}
		scan_bus(scl, sda);
		return;
	}

	// The F1's I2C pins (I2C1, I2C1 remapped, I2C2), both ways round
	static const char *pairs[][2] = {
		{ "PB6", "PB7" }, { "PB8", "PB9" }, { "PB10", "PB11" },
	};
	for( auto &pr : pairs ) {
		Pin a, b;
		parse_pin(pr[0], a);
		parse_pin(pr[1], b);
		scan_bus(a, b);
		scan_bus(b, a);
	}
}
