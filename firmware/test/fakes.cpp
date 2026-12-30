#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <FreeRTOS.h>
#include <task.h>

#include "fakes.h"
#include "sim.h"
#include "testlib.h"

#include "adc.h"
#include "balance.h"
#include "ble.h"
#include "buzzer.h"
#include "calib.h"
#include "console.h"
#include "eeprom.h"
#include "log.h"
#include "shiftreg.h"
#include "soc.h"

#include <libopencm3/cm3/scb.h>
#include <libopencm3/stm32/gpio.h>

namespace fake
{

bool unexpected_reset;

std::vector<MosEvent> mos_events;
MosState mos;
std::function<PulseResult(uint32_t)> pulse_model;
uint32_t pulses;
bool aux_ok = true;
int soc_pct = -1;
bool eeprom_read_fail, eeprom_write_fail;
int lock_owner = -1;
int soc_resets;
int32_t current_ma;
int16_t temps[AUX_NTC];
uint32_t cell_mv[BOARD_CELLS];
bool cells_on;
uint8_t eeprom[2048];
std::vector<LogLine> log;
bool shiftreg_on = true;


void set_setting(int n, uint32_t v)
{
	uint8_t *p = eeprom + 1 + n * 4;
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}


uint32_t get_setting(int n)
{
	const uint8_t *p = eeprom + 1 + n * 4;
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}


void set_switch_word(uint16_t w)
{
	eeprom[0x115] = (uint8_t)w;
	eeprom[0x116] = (uint8_t)(w >> 8);
}


void defaults()
{
	// Every settings word out of any range: setting::read() gives the
	// default (unsigned over max, signed under min)
	memset(eeprom, 0, sizeof eeprom);
	for (int n = 0; n <= 67; ++n)
		set_setting(n, 0x80000000u);
	for (int k = 0; k < BOARD_CELLS; ++k)
		cell_mv[k] = 3300;
	cells_on = false;
	for (int k = 0; k < AUX_NTC; ++k)
		temps[k] = AUX_NO_SENSOR;
	temps[0] = temps[1] = temps[AUX_NTC_MOS] = 250;
	current_ma = 0;
	aux_ok = true;
	soc_pct = -1;
	eeprom_read_fail = eeprom_write_fail = false;
	lock_owner = -1;
	soc_resets = 0;
	pulse_model = [](uint32_t) { return PulseResult { 0, false }; };
}


int log_find(const char *text, int from)
{
	for (int k = from < 0 ? 0 : from; k < (int)log.size(); ++k)
		if (log[k].text.find(text) != std::string::npos)
			return k;
	return -1;
}


int log_count(const char *text)
{
	int n = 0;
	for (const LogLine &l : log)
		if (l.text.find(text) != std::string::npos)
			++n;
	return n;
}


void log_dump()
{
	for (const LogLine &l : log)
		fprintf(stderr, "    [%7.3f] %s\n", l.t / 1000.0, l.text.c_str());
}


static void record(char what, bool on)
{
	mos_events.push_back({ sim::now_ms, what, on });
}

}

using namespace fake;


/* MOSFETs */
void mosfet_charge(bool on) { mos.charge = on; record('c', on); }
void mosfet_discharge(bool on) { mos.discharge = on; record('d', on); }
void mosfet_precharge(bool on) { mos.precharge = on; record('p', on); }
void mosfet_heater(bool on) { mos.heater = on; record('h', on); }

void mosfet_all_off()
{
	mosfet_charge(false);
	mosfet_discharge(false);
	mosfet_precharge(false);
	mosfet_heater(false);
}


MosState mosfet_state()
{
	MosState m = mos;
	m.short_circuit = !gpio_get(GPIOB, GPIO0);
	m.charge_overcurrent = !gpio_get(GPIOB, GPIO3);
	return m;
}


PulseResult mosfet_pulse(uint32_t us)
{
	++pulses;
	return pulse_model(us);
}


/* Aux chip */
void aux_receive(bool)
{
}


bool aux_current(AuxCurrent &c)
{
	c = AuxCurrent {};
	c.ma = current_ma;
	return aux_ok;
}


/* A frame a second, as the chip */
bool aux_temps(int16_t t[AUX_NTC], uint32_t *seq)
{
	memcpy(t, temps, sizeof temps);
	if (seq)
		*seq = xTaskGetTickCount() / pdMS_TO_TICKS(1000);
	return aux_ok;
}


/* Cells */
/* A real lock between the simulated tasks (as the firmware's mutex): a
 * task waits while another holds it; taking it twice is a deadlock there,
 * a failure here */
void hw_lock()
{
	int me = sim::current();
	if (fake::lock_owner == me)
		testlib::fail(__FILE__, __LINE__, "hw_lock() taken twice by one task");
	while (fake::lock_owner >= 0)
		vTaskDelay(1);
	fake::lock_owner = me;
}


void hw_unlock()
{
	fake::lock_owner = -1;
}
void cells_enable(bool on) { fake::cells_on = on; }
bool cells_enabled() { return fake::cells_on; }
bool cells_begin()
{
	if (fake::cells_on)
		return true;
	fake::cells_on = true;
	vTaskDelay(pdMS_TO_TICKS(10));
	return false;
}
void cells_round_put(const uint32_t *, int) {}


void cells_end(bool was)
{
	if (!was)
		fake::cells_on = false;
}
uint32_t cell_read_mv(int n) { return cell_mv[n]; }
void cells_set_wire_uohm(int, uint32_t) {}

/* Balancer, SOC, calibration. SOC weak: test_soc links the real soc.cpp */
bool balance_running() { return false; }
void balance_wire_rescan() {}
bool balance_wire(uint16_t *, uint32_t &abnormal) { abnormal = 0; return false; }
__attribute__((weak)) void soc_settings(uint32_t, uint32_t, uint32_t) {}
__attribute__((weak)) void soc_update(bool, uint32_t, uint32_t, uint32_t, uint32_t) {}
__attribute__((weak)) void soc_reset(const char *) { ++fake::soc_resets; }
__attribute__((weak)) bool soc_save_due() { return false; }
__attribute__((weak)) void soc_save(bool) {}
__attribute__((weak)) bool soc_get(uint8_t &pct, uint32_t &rem, uint32_t &cap)
{
	if (fake::soc_pct < 0)
		return false;
	pct = (uint8_t)fake::soc_pct;
	cap = 100000;		// the charge limit goes by these, not by pct
	rem = pct * 1000u;
	return true;
}
void calib_load_current() {}
void calib_load_tables() {}


/* EEPROM */
bool eeprom_read(uint16_t addr, uint8_t *buf, int n)
{
	if (fake::eeprom_read_fail || addr + n > (int)sizeof eeprom)
		return false;
	memcpy(buf, eeprom + addr, n);
	return true;
}


bool eeprom_write(uint16_t addr, const uint8_t *buf, int n)
{
	if (fake::eeprom_write_fail || addr + n > (int)sizeof eeprom)
		return false;
	memcpy(eeprom + addr, buf, n);
	return true;
}


bool eeprom_setting_read(int index, uint32_t def, uint32_t min, uint32_t max, bool is_signed,
	uint32_t &v)
{
	// As eeprom.cpp
	if (fake::eeprom_read_fail)
		return false;
	uint32_t w = get_setting(index);
	bool ok = is_signed ? (int32_t)w >= (int32_t)min && (int32_t)w <= (int32_t)max : w >= min && w <= max;
	v = ok ? w : def;
	return true;
}


uint32_t eeprom_setting(int index, uint32_t def, uint32_t min, uint32_t max, bool is_signed)
{
	uint32_t v;
	return eeprom_setting_read(index, def, min, max, is_signed, v) ? v : def;
}


/* Log and console */
void log_printf(const char *fmt, ...)
{
	char buf[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	log.push_back({ sim::now_ms, buf });
	if (getenv("TEST_VERBOSE"))
		fprintf(stderr, "    [%7.3f] %s\n", sim::now_ms / 1000.0, buf);
}


void console_printf(const char *, ...) {}
void console_puts(const char *) {}


/* button.cpp's other neighbours */
uint32_t adc_read_mv(uint8_t, int) { return 0; }
bool ble_powered() { return true; }
void ble_set_power(bool) {}
void buzzer_beep(uint32_t, uint32_t) {}
void shiftreg_enable(bool on) { shiftreg_on = on; }
void scb_reset_system() { abort(); }


/* The watchdog: nothing on the PC */
void watchdog_feed() {}
void resetinfo_step(uint8_t) {}
void resetinfo_scp_edge() {}
bool resetinfo_unexpected() { return fake::unexpected_reset; }

/* update.cpp: the bootloader rescue count (BKP_DR1) */
void boot_count_clear() {}
