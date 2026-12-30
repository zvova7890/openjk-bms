/*
 * App writes (jk_write.cpp): the battery type presets, and a setting's
 * range and order checks.
 */

#include <string.h>

#include <vector>

#include "fakes.h"
#include "sim.h"
#include "jk_protocol.h"
#include "jk_write.h"
#include "settings.h"
#include "testlib.h"

using namespace fake;

/* jk_write.cpp's other neighbours */
bool calib_pack_mv(uint32_t, const char *&) { return false; }
bool calib_current_ma(uint32_t, const char *&) { return false; }
void protect_charge_open() {}

namespace
{

uint8_t write(uint8_t code, uint32_t value)
{
	jk::Command c {};
	c.code = code;
	c.value = value;
	uint8_t changed;
	return jk_write(c, changed);
}

/* What a board has before: Li-ion, and its own capacity, trigger, wires */
void li_ion_board()
{
	const setting::Preset *p = setting::preset(0x68);
	for (const setting::PresetValue &x : p->v)
		if (x.id >= 0)
			set_setting(x.id, (uint32_t)x.v);
	set_setting(setting::CAPACITY_MAH, 3000);
	set_setting(setting::BAL_TRIGGER, 3);
	set_setting(setting::CELL_COUNT, 8);
	set_setting(setting::WIRE_UOHM + 2, 1234);
	set_setting(setting::PRECHARGE_S, 5);
}

}


TEST(preset_lifepo4_sets_the_cell_voltages_only)
{
	li_ion_board();
	CHECK_EQ(write(0x69, 4216920275u), jk::ACK_OK);	// the app's random value: ignored
	CHECK_EQ(get_setting(setting::CELL_OVP), 3650u);
	CHECK_EQ(get_setting(setting::CELL_OVPR), 3580u);
	CHECK_EQ(get_setting(setting::RCV_MV), 3600u);
	CHECK_EQ(get_setting(setting::CELL_UVP), 2580u);
	CHECK_EQ(get_setting(setting::POWEROFF_MV), 2500u);
	CHECK_EQ(get_setting(setting::SLEEP_MV), 3500u);
	// The rest stays
	CHECK_EQ(get_setting(setting::CAPACITY_MAH), 3000u);
	CHECK_EQ(get_setting(setting::BAL_TRIGGER), 3u);
	CHECK_EQ(get_setting(setting::CELL_COUNT), 8u);
	CHECK_EQ(get_setting(setting::WIRE_UOHM + 2), 1234u);
	CHECK_EQ(get_setting(setting::PRECHARGE_S), 5u);
	CHECK(log_find("JK: preset LiFePO4: 11 cell voltage settings") >= 0);
}


TEST(presets_back_and_forth)
{
	li_ion_board();
	// One by one the app's checks would refuse these (OVP 2700 not over
	// RCV 4190): the preset goes in as a whole
	CHECK_EQ(write(0x6a, 0), jk::ACK_OK);
	CHECK_EQ(get_setting(setting::CELL_OVP), 2700u);
	CHECK_EQ(get_setting(setting::BAL_START_MV), 2000u);
	CHECK_EQ(write(0x68, 0), jk::ACK_OK);
	CHECK_EQ(get_setting(setting::CELL_OVP), 4200u);
	CHECK_EQ(get_setting(setting::SOC0_MV), 2840u);
}


TEST(every_preset_passes_the_app_order_checks_afterwards)
{
	// After a preset, writing each of its values again through the app's
	// own path (range and order checks) is accepted
	for (uint8_t code : { 0x68, 0x69, 0x6a }) {
		li_ion_board();
		CHECK_EQ(write(code, 0), jk::ACK_OK);
		for (const setting::PresetValue &x : setting::preset(code)->v)
			if (x.id >= 0)
				CHECK_EQ(write((uint8_t)(x.id + 1), (uint32_t)x.v), jk::ACK_OK);
	}
}


TEST(a_setting_out_of_order_is_refused)
{
	li_ion_board();
	CHECK_EQ(write(setting::CELL_OVP + 1, 4100), jk::ACK_FAILED);	// not over RCV 4190
	CHECK_EQ(get_setting(setting::CELL_OVP), 4200u);
	CHECK_EQ(write(setting::CELL_OVP + 1, 4300), jk::ACK_OK);
}


TEST(timer_command_still_unsupported)
{
	CHECK_EQ(write(0x6b, 0), jk::ACK_UNKNOWN);
	CHECK(log_find("JK: command 0x6b = 0 not supported") >= 0);
}


namespace
{

/* A whole board: every setting at its default, then li_ion_board() */
void whole_board()
{
	for (const setting::Def &d : setting::TABLE)
		for (int c = 0; c < d.count; ++c)
			set_setting(d.n + c, (uint32_t)d.def);
	li_ion_board();
}

/* An exported .jkcfg's frames, as the app sends them back: the settings
 * (from the board's EEPROM block now) as 04, a device info as 07 */
std::vector<uint8_t> frame(uint8_t type)
{
	std::vector<uint8_t> f(jk::FRAME_LEN);
	const uint8_t head[] = { 0x55, 0xaa, 0xeb, 0x90 };
	memcpy(f.data(), head, 4);
	f[4] = type;
	if (type == jk::FRAME_IMPORT_SETTINGS)
		memcpy(f.data() + 6, eeprom + 1, setting::WORDS * 4);
	return f;
}

void finish(std::vector<uint8_t> &f)
{
	uint8_t s = 0;
	for (int i = 0; i < jk::FRAME_LEN - 1; ++i)
		s += f[i];
	f[jk::FRAME_LEN - 1] = s;
}

void put_word(std::vector<uint8_t> &f, int n, uint32_t v)
{
	for (int i = 0; i < 4; ++i)
		f[6 + 4 * n + i] = (uint8_t)(v >> (8 * i));
}

std::vector<uint8_t> device_info(const char *model, const char *setup_password = "")
{
	std::vector<uint8_t> f = frame(jk::FRAME_IMPORT_DEVICE_INFO);
	strncpy((char *)f.data() + 6, model, 16);
	strncpy((char *)f.data() + 30, "21.00", 8);
	strncpy((char *)f.data() + 46, "OldName", 16);
	strncpy((char *)f.data() + 118, setup_password, 16);
	finish(f);
	return f;
}

uint8_t import(const std::vector<uint8_t> &f)
{
	uint8_t changed;
	return jk_import(f.data(), changed);
}

}


TEST(import_takes_the_settings_after_the_device_info)
{
	whole_board();
	std::vector<uint8_t> s = frame(jk::FRAME_IMPORT_SETTINGS);
	put_word(s, setting::CAPACITY_MAH, 314000);
	put_word(s, setting::CELL_COUNT, 4);
	put_word(s, 34 + 2, 1234);			// cell 3's wire, uOhm
	finish(s);
	sim::now_ms += 60000;
	CHECK_EQ(import(s), jk::ACK_FAILED);		// no device info just before
	CHECK_EQ(get_setting(setting::CAPACITY_MAH), 3000u);

	CHECK_EQ(import(device_info(BMS_MODEL)), jk::ACK_OK);
	sim::now_ms += 800;				// the app's wait
	CHECK_EQ(import(s), jk::ACK_OK);
	CHECK_EQ(get_setting(setting::CAPACITY_MAH), 314000u);
	CHECK_EQ(get_setting(setting::CELL_COUNT), 4u);
	CHECK_EQ(get_setting(34 + 2), 1234u);
	CHECK_EQ(eeprom[0], 0x5a);
	CHECK_EQ(import(s), jk::ACK_FAILED);		// once per device info
}


TEST(import_refuses_another_model_and_late_settings)
{
	whole_board();
	std::vector<uint8_t> s = frame(jk::FRAME_IMPORT_SETTINGS);
	put_word(s, setting::CAPACITY_MAH, 50000);
	finish(s);
	CHECK_EQ(import(device_info("JK-B2A24S20P")), jk::ACK_FAILED);
	CHECK_EQ(import(s), jk::ACK_FAILED);
	CHECK_EQ(import(device_info(BMS_MODEL)), jk::ACK_OK);
	sim::now_ms += JK_IMPORT_WINDOW_MS + 1;
	CHECK_EQ(import(s), jk::ACK_FAILED);
	CHECK_EQ(get_setting(setting::CAPACITY_MAH), 3000u);
}


TEST(import_checks_every_setting_before_writing)
{
	whole_board();
	std::vector<uint8_t> s = frame(jk::FRAME_IMPORT_SETTINGS);
	put_word(s, setting::CAPACITY_MAH, 50000);
	put_word(s, setting::CELL_OVP, 3000);		// under its recovery: out of order
	finish(s);
	CHECK_EQ(import(device_info(BMS_MODEL)), jk::ACK_OK);
	CHECK_EQ(import(s), jk::ACK_FAILED);
	CHECK_EQ(get_setting(setting::CAPACITY_MAH), 3000u);	// nothing written
	CHECK(log_find("JK: import: setting") >= 0);

	put_word(s, setting::CELL_OVP, 4200);
	put_word(s, setting::CELL_COUNT, BOARD_CELLS + 1);	// over this board's
	finish(s);
	CHECK_EQ(import(device_info(BMS_MODEL)), jk::ACK_OK);
	CHECK_EQ(import(s), jk::ACK_FAILED);
	CHECK_EQ(get_setting(setting::CAPACITY_MAH), 3000u);
}


TEST(import_keeps_the_name_takes_the_passwords)
{
	whole_board();
	eeprom[JK_DEVINFO_MARKER] = 0x5a;
	memset(eeprom + JK_DEVINFO_ADDR, 0, JK_DEVINFO_LEN);
	strcpy((char *)eeprom + JK_DEVINFO_ADDR, BMS_MODEL);
	strcpy((char *)eeprom + JK_DEVINFO_ADDR + 40, "NewName");
	CHECK_EQ(import(device_info(BMS_MODEL, "424242")), jk::ACK_OK);
	CHECK(!strcmp((char *)eeprom + JK_DEVINFO_ADDR + 40, "NewName"));
	CHECK(!strcmp((char *)eeprom + JK_DEVINFO_ADDR + 112, "424242"));
	eeprom[JK_DEVINFO_MARKER] = 0xff;
}
