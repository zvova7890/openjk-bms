#include <string.h>

#include <FreeRTOS.h>
#include <task.h>

#include "aux.h"
#include "balance.h"
#include "board.h"
#include "cells.h"
#include "eeprom.h"
#include "jk_frames.h"
#include "jk_protocol.h"
#include "jk_write.h"
#include "mosfet.h"
#include "precharge.h"
#include "protect.h"
#include "settings.h"
#include "soc.h"
#include "syslog.h"

/* The frames for the app, Bluetooth (ble.cpp) and RS485 (rs485.cpp)
 * alike. Both are served by the Bluetooth task: no lock */
/* EEPROM settings for the frames, read again this often */
#define SETTINGS_MS 10000

static jk::Settings settings;
static TickType_t settings_at;
static bool settings_read;
/* Under hw_lock(): the EEPROM bus is shared */
static void refresh_settings(bool force)
{
	if( !force && settings_read && xTaskGetTickCount() - settings_at < pdMS_TO_TICKS(SETTINGS_MS) )
		return;
	hw_lock();
	for( int n = 0; n < 34; ++n )
		settings.word[n] = eeprom_setting(n, settings.word[n], 0, 0xffffffffu);
	settings.address = (uint16_t)setting::read(setting::ADDRESS);
	settings.precharge_s = setting::read(setting::PRECHARGE_S);
	hw_unlock();
	settings_at = xTaskGetTickCount();
	settings_read = true;
}


/* n bytes at addr, if the block's marker byte is right */
static bool read_block(uint16_t marker_at, uint16_t addr, uint8_t *buf, int n)
{
	uint8_t marker = 0;
	hw_lock();
	bool ok = eeprom_read(marker_at, &marker, 1) && marker == 0x5a && eeprom_read(addr, buf, n);
	hw_unlock();
	return ok;
}


void jk_frames_reread()
{
	refresh_settings(true);
}


void jk_frames_device_name(char *name)
{
	if (!read_block(JK_DEVINFO_MARKER, JK_DEVINFO_ADDR + 40, (uint8_t *)name, 16))
		strncpy(name, BMS_NAME, 16);
}


/* Both blocks go from the EEPROM straight into their place in the frame:
 * no copies in RAM */
void jk_frame_settings(uint8_t *f, uint8_t counter)
{
	refresh_settings(true);
	bool ok = read_block(0, 1, f + 6, 0x124);
	jk::build_settings(f, counter, settings, ok ? f + 6 : nullptr);
}


void jk_frame_device_info(uint8_t *f, uint8_t counter)
{
	bool ok = read_block(JK_DEVINFO_MARKER, JK_DEVINFO_ADDR, f + 6, JK_DEVINFO_LEN);
	jk::build_device_info(f, counter, syslog_run_s(), syslog_power_ons(), ok ? f + 6 : nullptr);
}


void jk_frame_cell_info(uint8_t *f, uint8_t counter)
{
	refresh_settings(false);
	jk::CellData c;

	uint16_t mv[BOARD_CELLS];
	int n = protect_cells(mv);
	c.count = (uint8_t)n;
	for( int i = 0; i < n; ++i )
		c.mv[i] = mv[i];

	AuxCurrent cur;
	if( aux_current(cur) )
		c.current_ma = cur.ma;
	int16_t t[AUX_NTC];
	if( aux_temps(t) ) {
		// Bypassed battery sensors: shown as not fitted, as the original
		if (protect_temps_bypassed())
			for (int k = 0; k < BATTERY_NTC; ++k)
				t[k] = AUX_NO_SENSOR;
		c.temp1_dc = t[0];
		c.temp2_dc = BATTERY_NTC > 1 ? t[1] : AUX_NO_SENSOR;
		c.mos_temp_dc = t[AUX_NTC_MOS];
		if( t[AUX_NTC_MOS] != AUX_NO_SENSOR )
			c.sensors |= 1;
		for( int k = 0; k < BATTERY_NTC && k < 5; ++k )
			if( t[k] != AUX_NO_SENSOR )
				c.sensors |= (uint8_t)(2 << k);
	}

	MosState m = mosfet_state();
	c.charge_on = m.charge;
	c.discharge_on = m.discharge;
	c.precharge_on = m.precharge || precharge_running();
	int bal_ma;
	c.balance_action = (uint8_t)balance_action(bal_ma, c.balance_draw, c.balance_push);
	{
		uint16_t mohm[BOARD_CELLS];
		uint32_t abnormal;
		c.wire_valid = balance_wire(mohm, abnormal);
		if( c.wire_valid ) {
			for( int k = 0; k < BOARD_CELLS; ++k )
				c.resistance_mohm[k] = mohm[k];
			c.wire_abnormal = c.count >= 32 ? abnormal : abnormal & ((1u << c.count) - 1);
		}
	}
	if( c.wire_abnormal )
		c.alarms |= 1u << 0;	// abnormal balance wire
	if( !protect_cells_ok() )
		c.alarms |= 1u << 2;	// cell count not equal to the settings
	c.alarms |= protect_alarms();
	c.sleep_s = protect_sleep_s();
	// As the original (FUN_08009c7a): the type follows the cell OVP
	uint32_t ovp = settings.word[3];
	c.cell_type = ovp < 2800 ? 2 : ovp < 4000 ? 0 : ovp < 4500 ? 1 : 3;
	c.balance_on = balance_running();
	c.balance_ma = (int16_t)balance_real_ma(bal_ma);	// real mA, not PA6

	// Charge counting (soc.h)
	c.nominal_mah = settings.word[31];
	uint32_t cap;
	if( !soc_get(c.soc, c.remaining_mah, cap) )
		c.soc = 0, c.remaining_mah = 0;
	else
		c.nominal_mah = cap;	// the learned full capacity, as the original
	soc_cycles(c.cycles, c.cycle_mah);
	c.run_s = syslog_run_s();
	uint32_t rtc;
	if (clock_get(rtc))
		c.rtc_s = rtc;

	jk::build_cell_info(f, counter, c);
}
