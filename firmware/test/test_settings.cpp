/*
 * setting::keep(): the last value read stays when the EEPROM doesn't
 * answer, as the balancer reads its settings (balance.cpp)
 */

#include "settings.h"
#include "fakes.h"
#include "testlib.h"

using namespace fake;


TEST(keep_reads_the_value)
{
	set_setting(setting::BAL_TRIGGER, 15);
	setting::Kept k = {};
	CHECK(setting::keep(setting::BAL_TRIGGER, k));
	CHECK(k.known);
	CHECK_EQ(k.v, 15u);
}


TEST(keep_holds_the_last_value_when_unreadable)
{
	set_setting(setting::BAL_ON, 0);		// switched off by the user
	set_setting(setting::BAL_START_MV, 3400);
	setting::Kept on = {}, start = {};
	CHECK(setting::keep(setting::BAL_ON, on));
	CHECK(setting::keep(setting::BAL_START_MV, start));
	eeprom_read_fail = true;
	set_setting(setting::BAL_ON, 1);		// not seen while unreadable
	CHECK(!setting::keep(setting::BAL_ON, on));
	CHECK(!setting::keep(setting::BAL_START_MV, start));
	CHECK_EQ(on.v, 0u);
	CHECK_EQ(start.v, 3400u);
	eeprom_read_fail = false;
	CHECK(setting::keep(setting::BAL_ON, on));
	CHECK_EQ(on.v, 1u);
}


TEST(keep_gives_the_default_until_first_read)
{
	eeprom_read_fail = true;
	setting::Kept on = {}, ma = {};
	CHECK(!setting::keep(setting::BAL_ON, on));
	CHECK(!setting::keep(setting::BAL_MA, ma));
	CHECK(!on.known);
	CHECK_EQ(on.v, setting::default_of(setting::BAL_ON));
	CHECK_EQ(on.v, 0u);				// the balancer: off
	CHECK_EQ(ma.v, setting::default_of(setting::BAL_MA));
}


TEST(keep_blank_word_gives_the_default)
{
	set_setting(setting::BAL_START_MV, 0xffffffffu);	// blank: out of range
	setting::Kept k = { 3400, true };
	CHECK(setting::keep(setting::BAL_START_MV, k));
	CHECK_EQ(k.v, setting::default_of(setting::BAL_START_MV));
}
