/*
 * SOC (soc.cpp): 100 % only once full, as the original. The checks call
 * soc_update() every 500 ms of simulated time, as protection does
 */

#include "soc.h"
#include "fakes.h"
#include "sim.h"
#include "testlib.h"

using namespace fake;

namespace
{

const uint32_t CAP_MAH = 1000, SOC0 = 3000, SOC100 = 4150;

/* n checks of 500 ms; pack mV 0: no self consumption in these */
void run(int n, uint32_t max_mv, uint32_t avg_mv)
{
	for (int k = 0; k < n; ++k) {
		sim::now_ms += 500;
		soc_update(true, SOC0 + 100, max_mv, avg_mv, 0);
	}
}

uint8_t pct()
{
	uint8_t p;
	uint32_t rem, cap;
	CHECK(soc_get(p, rem, cap));
	return p;
}

uint32_t remaining()
{
	uint8_t p;
	uint32_t rem, cap;
	CHECK(soc_get(p, rem, cap));
	return rem;
}

void start(uint32_t avg_mv)
{
	soc_settings(CAP_MAH, SOC0, SOC100);
	soc_update(true, avg_mv, avg_mv, avg_mv, 0);
}

}


TEST(soc_holds_at_99_until_full)
{
	start(3575);			// 50 % from voltage
	CHECK_EQ(pct(), 50);
	current_ma = 10000;		// 10 A: 500 mAh in 180 s
	run(2 * 400, 4100, 4000);	// counted past full, the cells not there
	CHECK_EQ(pct(), 99);
	CHECK_EQ(remaining(), CAP_MAH * 99 / 100);
	run(4, SOC100, 4100);		// at the 100 % voltage, charging: full
	CHECK_EQ(pct(), 100);
	CHECK_EQ(remaining(), CAP_MAH);
}


TEST(soc_counts_down_from_full)
{
	start(3575);
	current_ma = 10000;
	run(2 * 400, SOC100, 4100);
	CHECK_EQ(pct(), 100);
	current_ma = -10000;		// 10 A out: 1 % (10 mAh) in 3.6 s
	run(2, 4000, 3900);		// 1 s: 2.8 mAh, 99.7 %: rounded
	CHECK(remaining() < CAP_MAH);
	CHECK_EQ(pct(), 100);
	run(18, 4000, 3900);		// 10 s: 27.8 mAh, 97.2 %
	CHECK(remaining() <= CAP_MAH - 27 && remaining() >= CAP_MAH - 29);
	CHECK_EQ(pct(), 97);
}


TEST(soc_from_voltage_at_the_full_voltage_is_99_until_full)
{
	start(SOC100 + 20);		// resting at the full voltage
	CHECK_EQ(pct(), 99);
	current_ma = 0;
	run(4, SOC100 + 20, SOC100 + 20);	// idle counts as not discharging
	CHECK_EQ(pct(), 100);
}


/* Saved at 100 % (only full gives that): after a restart it was full, even
 * with the cells settled under the 100 % voltage */
void saved_soc(uint32_t uah)
{
	uint8_t *p = eeprom + 0x3b0;
	p[0] = 0x5a;
	for (int k = 0; k < 4; ++k)
		p[1 + k] = (uint8_t)(uah >> (8 * k));
	p[5] = (uint8_t)(p[1] + p[2] + p[3] + p[4]);
}


TEST(soc_saved_full_stays_100_after_a_restart)
{
	saved_soc(CAP_MAH * 1000);
	start(4100);
	CHECK_EQ(pct(), 100);
	current_ma = 0;
	run(10, 4100, 4090);
	CHECK_EQ(pct(), 100);
}


TEST(soc_saved_under_full_still_holds_at_99)
{
	saved_soc(CAP_MAH * 1000 * 98 / 100);
	start(4100);
	current_ma = 10000;
	run(2 * 30, 4100, 4090);	// 83 mAh more, not at the full voltage
	CHECK_EQ(pct(), 99);
}


/* Time to a level: at a steady current, once averaged */
TEST(soc_eta_charging_to_a_level_and_discharging_to_empty)
{
	start(3575);			// 50 %: 500 of 1000 mAh
	int32_t ma;
	uint32_t min;
	current_ma = 50;		// idle-ish: none
	run(2 * 120, 4000, 3600);
	CHECK(!soc_eta(80, ma, min));
	current_ma = 1000;		// 1 A in
	run(2 * 300, 4000, 3600);	// 5 min: the average there; +83 mAh
	CHECK(soc_eta(80, ma, min));
	CHECK(ma >= 990 && ma <= 1000);
	// 800 - ~588 mAh at 1 A: ~12.7 min
	CHECK(min >= 12 && min <= 13);
	CHECK(soc_eta(100, ma, min));
	CHECK(min >= 24 && min <= 25);	// to 100 %: 1000 - 588
	current_ma = -2000;		// 2 A out
	run(2 * 300, 4000, 3600);	// -167 mAh: ~421 left
	CHECK(soc_eta(80, ma, min));
	CHECK(ma <= -1970);		// from +1 A: ~e^-5 of the step left
	CHECK(min >= 12 && min <= 13);	// 421 mAh at 2 A
}


/* Past the level already: 0 */
TEST(soc_eta_at_the_level)
{
	start(3575);
	current_ma = 1000;
	run(2 * 300, 4000, 3600);
	int32_t ma;
	uint32_t min;
	CHECK(soc_eta(50, ma, min));
	CHECK_EQ(min, 0u);
}


/* Charging stopped, or turned to discharging: at once, not after the
 * average's minute */
TEST(soc_eta_follows_a_stop_and_a_turn_at_once)
{
	start(3575);
	current_ma = 1300;
	run(2 * 300, 4000, 3600);
	int32_t ma;
	uint32_t min;
	CHECK(soc_eta(100, ma, min) && ma > 0);
	current_ma = 0;
	run(1, 4000, 3600);
	CHECK(!soc_eta(100, ma, min));
	current_ma = 1300;
	run(2 * 300, 4000, 3600);
	current_ma = -800;
	run(1, 4000, 3600);
	CHECK(soc_eta(100, ma, min));
	CHECK_EQ(ma, -800);
}
