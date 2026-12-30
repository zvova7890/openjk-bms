/*
 * The app tables worked out from the model (settings.h, model.h):
 * the original's flags plus this firmware's, and the write commands' ranges.
 */

#include <string.h>

#include "settings.h"
#include "testlib.h"

namespace
{

/* The original 15.41 sends these (device info 150, EEPROM 0x11a) */
const uint8_t STOCK_COMMANDS[32] = {
	0xff, 0xff, 0xff, 0xff, 0x1f, 0xe9, 0x1d, 0x02, 0x00, 0x00, 0x00, 0x00, 0x90, 0x1f, 0x00, 0x00,
	0x00, 0x00, 0xc0, 0xd8, 0xe7, 0xf7, 0x3c, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
const uint8_t STOCK_SHOW[9] = { 0xfe, 0xff, 0xff, 0xff, 0x1f, 0xe9, 0x1d, 0x02, 0x00 };

bool bit(const uint8_t *b, int n)
{
	return b[n / 8] >> (n % 8) & 1;
}

}


/* Stock's, plus the precharge time, minus 0xa7 (detail logs: not kept, so
 * the app hides its menu) */
TEST(commands_are_stock_plus_precharge_time)
{
	for (int n = 0; n < 256; ++n) {
		bool want = (bit(STOCK_COMMANDS, n) || n == 0x25) && n != 0xa7;
		if (bit(setting::APP_COMMANDS, n) != want)
			testlib::fail(__FILE__, __LINE__, "command bit " + std::to_string(n));
	}
}


TEST(show_flags_are_stock_plus_precharge_field)
{
	for (int n = 0; n < 72; ++n) {
		bool want = bit(STOCK_SHOW, n) || n == 36 + 1;
		if (bit(setting::APP_SHOW, n) != want)
			testlib::fail(__FILE__, __LINE__, "show bit " + std::to_string(n));
	}
}


TEST(write_commands_map_to_their_words)
{
	const setting::AppRange *a = setting::app_range(0x25);
	CHECK(a);
	CHECK_EQ((int)a->n, 67);
	CHECK_EQ(a->min, 0);
	CHECK_EQ(a->max, 300);
	a = setting::app_range(0x24);
	CHECK(a && a->n == 66);
	a = setting::app_range(0x10);		// discharge OCP delay (setting 15), 2..600
	CHECK(a && a->n == 15 && a->min == 2 && a->max == 600);
	a = setting::app_range(0x02);		// cell UVP: under SOC 0 %, over power-off
	CHECK(a && a->under == 7 && a->over == 10);
	CHECK(!setting::app_range(0x23));	// wire resistance: its own command
	CHECK(!setting::app_range(0x26));
}
