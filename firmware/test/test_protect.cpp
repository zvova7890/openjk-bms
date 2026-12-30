/*
 * Protection, precharge and power-off scenarios against the real
 * protect.cpp / precharge.cpp / button.cpp, on the simulated scheduler.
 * protect.cpp is included for its static state (check(), the ISRs).
 */

#include "../protect.cpp"

#include "button.h"
#include "jk_write.h"
#include "fakes.h"
#include "sim.h"
#include "testlib.h"

using namespace fake;

/* jk_write.cpp's neighbours not in these tests */
bool calib_pack_mv(uint32_t, const char *&) { return false; }
bool calib_current_ma(uint32_t, const char *&) { return false; }

namespace
{

/* As main.cpp: the precharge task first, then protection */
void boot(uint32_t run_ms = 2000)
{
	precharge_init();
	protect_init();
	sim::run_for(run_ms);
}


/* The time of the first change of what to on after t; ~0u: none */
uint32_t first(char what, bool on, uint32_t after = 0)
{
	for (const MosEvent &e : mos_events)
		if (e.what == what && e.on == on && e.t >= after)
			return e.t;
	return ~0u;
}


bool discharge_on() { return mos.discharge; }
bool discharge_off() { return !mos.discharge; }


/* A short on the discharge side: the comparator line low, its interrupt */
void short_circuit()
{
	sim::gpio[GPIOB] &= (uint16_t)~GPIO0;
	exti0_isr();
}


void short_gone()
{
	sim::gpio[GPIOB] |= GPIO0;
}


void reload_settings()
{
	protect_reload();
	sim::run_for(600);
}

}


TEST(boot_switches_both_on)
{
	boot();
	CHECK(mos.charge);
	CHECK(mos.discharge);
	CHECK(log_find("prot: discharge on (auto)") >= 0);
	CHECK_EQ(protect_alarms(), 0u);
}


TEST(switches_off_in_eeprom_keep_mosfets_off)
{
	set_setting(setting::CHG_ON, 0);
	set_setting(setting::DSG_ON, 0);
	boot(5000);
	CHECK(!mos.charge);
	CHECK(!mos.discharge);
}


TEST(measurement_on_only_while_reading)
{
	boot(1000);
	// Over 3 s, sampled every ms: on for the readings only (~10 ms of 500)
	int on = 0;
	for (int k = 0; k < 3000; ++k) {
		sim::run_for(1);
		on += cells_on;
	}
	CHECK(on > 0);
	CHECK(on < 3000 / 10);
}


TEST(app_switch_acts_at_once)
{
	boot(1000);
	CHECK(mos.discharge);
	// Off, then on again, each at a random point of the 500 ms pass
	sim::run_for(137);
	set_setting(setting::DSG_ON, 0);
	uint32_t at = sim::now_ms;
	protect_reload();
	CHECK(sim::run_until([] { return !mos.discharge; }, 400));
	CHECK(sim::now_ms - at <= 50);
	sim::run_for(311);
	set_setting(setting::DSG_ON, 1);
	at = sim::now_ms;
	protect_reload();
	CHECK(sim::run_until([] { return mos.discharge; }, 400));
	CHECK(sim::now_ms - at <= 50);
	// Without a reload: still picked up by the 10 s re-read (SETTINGS_MS)
	set_setting(setting::DSG_ON, 0);
	CHECK(sim::run_until([] { return !mos.discharge; }, 10600));
}


TEST(discharge_ocp_trips_after_delay_and_recovers)
{
	set_setting(setting::DSG_MA, 10000);
	set_setting(setting::DSG_OC_S, 3);
	set_setting(setting::DSG_OC_REC_S, 5);
	boot();
	uint32_t start = sim::now_ms;
	fake::current_ma = -15000;
	CHECK(sim::run_until(discharge_off, 5000));
	uint32_t t = sim::now_ms - start;
	CHECK(t >= 3000 && t <= 3600);
	CHECK(log_find("discharge over-current SET at 15.00 A (peak 15.00 A over 3 s, limit 10.00 A)") >= 0);
	CHECK(protect_alarms() & (1u << 13));

	fake::current_ma = 0;
	uint32_t off = sim::now_ms;
	CHECK(sim::run_until(discharge_on, 7000));
	CHECK(sim::now_ms - off >= 5000);
	CHECK(!(protect_alarms() & (1u << 13)));
}


TEST(ocp_logs_the_peak_over_the_delay)
{
	set_setting(setting::DSG_MA, 10000);
	set_setting(setting::DSG_OC_S, 3);
	boot();
	fake::current_ma = -20000;
	sim::run_for(1000);
	fake::current_ma = -12000;
	CHECK(sim::run_until(discharge_off, 5000));
	CHECK(log_find("SET at 12.00 A (peak 20.00 A over 3 s") >= 0);
}


TEST(short_circuit_cuts_then_recovers)
{
	boot();
	short_circuit();
	sim::run_for(2);
	CHECK(!mos.discharge);
	short_gone();
	sim::run_for(600);
	CHECK(protect_alarms() & (1u << 14));
	uint32_t at = sim::now_ms;
	CHECK(sim::run_until(discharge_on, 7000));
	CHECK(sim::now_ms - at >= 4000);	// scp_rec_s 5 s from the trip
	CHECK(!(protect_alarms() & (1u << 14)));
}


TEST(short_circuit_glitch_is_ignored)
{
	boot();
	// Low long enough for the ISR's part (the delay's 500 us), high again
	// before the tick hook's 1 ms: a glitch, no trip
	short_circuit();
	short_gone();
	sim::run_for(1000);
	CHECK(mos.discharge);
	CHECK(log_find("short circuit SET") < 0);
}


TEST(five_shorts_in_a_row_lock_discharge_out)
{
	boot();
	for (int k = 0; k < 5; ++k) {
		CHECK(sim::run_until(discharge_on, 8000));
		short_circuit();
		sim::run_for(2);
		short_gone();
	}
	sim::run_for(10000);
	CHECK(!mos.discharge);
	CHECK(protect_alarms() & (1u << 24));
	CHECK_EQ(get_setting(setting::DSG_ON), 0u);
	CHECK(log_find("discharge switch off, SCP release failed") >= 0);

	// The app turns the switch on again: cleared, discharge back
	set_setting(setting::DSG_ON, 1);
	reload_settings();
	CHECK(sim::run_until(discharge_on, 2000));
	CHECK(!(protect_alarms() & (1u << 24)));
}


TEST(spaced_out_shorts_do_not_lock_out)
{
	boot();
	for (int k = 0; k < 6; ++k) {
		CHECK(sim::run_until(discharge_on, 8000));
		sim::run_for(1000);	// over SCP_REPEAT_MS after the recovery
		short_circuit();
		sim::run_for(2);
		short_gone();
	}
	CHECK(sim::run_until(discharge_on, 8000));
	CHECK(!(protect_alarms() & (1u << 24)));
}


TEST(discharge_on_while_charging_though_blocked)
{
	set_setting(setting::DSG_ON, 0);
	boot();
	CHECK(!mos.discharge);
	fake::current_ma = 1500;
	CHECK(sim::run_until(discharge_on, 1500));
	CHECK(log_find("discharge on while charging (1500 mA") >= 0);
	fake::current_ma = 350;		// between the thresholds: stays on
	sim::run_for(2000);
	CHECK(mos.discharge);
	fake::current_ma = 200;
	CHECK(sim::run_until(discharge_off, 1500));
	CHECK(log_find("discharge off (charging stopped)") >= 0);
}


TEST(charge_on_while_discharging_though_blocked)
{
	set_setting(setting::CHG_ON, 0);
	boot();
	CHECK(!mos.charge);
	fake::current_ma = -400;		// under 0.5 A: stays on the body diode
	sim::run_for(1500);
	CHECK(!mos.charge);
	fake::current_ma = -600;
	sim::run_for(1500);
	CHECK(mos.charge);
	CHECK(log_find("charge on while discharging (600 mA") >= 0);
	fake::current_ma = -200;
	sim::run_for(1500);
	CHECK(!mos.charge);
	CHECK(log_find("charge off (discharging stopped)") >= 0);
}


TEST(no_discharge_assist_while_short_recovers)
{
	boot();
	short_circuit();
	sim::run_for(2);
	short_gone();
	fake::current_ma = 3000;
	sim::run_for(3000);	// recovery is 5 s
	CHECK(!mos.discharge);
}


TEST(no_assist_in_manual_mode)
{
	set_setting(setting::DSG_ON, 0);
	boot();
	auto_mode = false;
	fake::current_ma = 3000;
	sim::run_for(3000);
	CHECK(!mos.discharge);
}


TEST(precharge_pulses_for_the_time_then_switches_on)
{
	set_setting(setting::PRECHARGE_S, 3);
	boot(500);
	CHECK(sim::run_until(discharge_on, 6000));
	uint32_t on_ms = first('d', true);
	CHECK(pulses >= 1499 && pulses <= 1501);	// 3 s, 2 ms apart
	CHECK(log_find("precharge: done, 1500 pulses, 0 comparator trips: discharge on") >= 0);
	int start = log_find("precharge: 3 s (pulse 30 us every 2 ms)");
	CHECK(start >= 0);
	CHECK(on_ms - log[start].t >= 3000);
}


TEST(precharge_aborts_on_a_fault)
{
	set_setting(setting::PRECHARGE_S, 5);
	boot(1000);
	CHECK(precharge_running());
	for (uint32_t &mv : cell_mv)
		mv = 2700;	// under cell UVP
	sim::run_for(6000);
	CHECK(!precharge_running());
	CHECK_EQ(first('d', true), ~0u);
	CHECK(log_find("precharge: discharge not on") >= 0);
}


TEST(precharge_into_a_short_trips_and_locks_out)
{
	set_setting(setting::PRECHARGE_S, 3);
	pulse_model = [](uint32_t) { return PulseResult { 1000, true }; };
	boot(1000);
	CHECK(log_find("every pulse trips the comparator") >= 0);
	sim::run_for(600);		// the next protection pass sets the fault
	CHECK(protect_alarms() & (1u << 14));
	CHECK_EQ(first('d', true), ~0u);
	// Each recovery precharges into it again: locked out after five
	sim::run_for(60000);
	CHECK_EQ(first('d', true), ~0u);
	CHECK(protect_alarms() & (1u << 24));
}


TEST(power_off_keeps_mosfets_off)
{
	set_setting(setting::PRECHARGE_S, 1);
	boot(3000);
	CHECK(mos.discharge && mos.charge);
	uint32_t t = sim::now_ms;
	power_off(0);
	sim::run_for(10000);		// the button still held, or probe power
	CHECK(!mos.discharge);
	CHECK(!mos.charge);
	CHECK_EQ(first('d', true, t), ~0u);
	CHECK_EQ(first('c', true, t), ~0u);
	CHECK(!shiftreg_on);
}


TEST(power_off_during_precharge)
{
	set_setting(setting::PRECHARGE_S, 5);
	boot(1000);
	CHECK(precharge_running());
	uint32_t t = sim::now_ms;
	power_off(0);
	sim::run_for(10000);
	CHECK(!precharge_running());
	CHECK_EQ(first('d', true, t), ~0u);
}


TEST(alarm_bits_follow_the_faults)
{
	boot();
	cell_mv[3] = 4250;		// over cell OVP 4200
	sim::run_for(1500);
	CHECK(protect_alarms() & (1u << 4));
	CHECK(!mos.charge);
	cell_mv[3] = 3300;
	cell_mv[5] = 2700;		// under cell UVP 2800
	sim::run_for(1500);
	CHECK(!(protect_alarms() & (1u << 4)));
	CHECK(protect_alarms() & (1u << 11));
	cell_mv[5] = 3300;
	temps[AUX_NTC_MOS] = 850;	// over MOS OTP 80 C
	sim::run_for(2000);	// two frames
	CHECK(protect_alarms() & (1u << 1));
	temps[AUX_NTC_MOS] = 250;
	temps[0] = 750;			// over charge / discharge OTP 70 C
	sim::run_for(2000);	// two frames
	CHECK(protect_alarms() & (1u << 8));
	CHECK(protect_alarms() & (1u << 15));
	temps[0] = 0;			// under charge UTP 2 C
	sim::run_for(2000);	// two frames
	CHECK(protect_alarms() & (1u << 9));
	aux_ok = false;
	sim::run_for(1000);
	CHECK(protect_alarms() & (1u << 10));
}


TEST(temperature_fault_needs_two_frames_in_a_row)
{
	boot();
	temps[0] = 0;			// under charge UTP 2 C: one frame
	sim::run_for(1000);
	CHECK(mos.charge);
	CHECK(!(protect_alarms() & (1u << 9)));
	temps[0] = 250;
	sim::run_for(2000);
	CHECK(mos.charge);
	temps[AUX_NTC_MOS] = 850;	// over MOS OTP: one frame
	sim::run_for(1000);
	CHECK(mos.discharge);
	CHECK(!(protect_alarms() & (1u << 1)));
	temps[AUX_NTC_MOS] = 250;
	sim::run_for(2000);
	CHECK(mos.discharge);
	temps[0] = 0;			// two frames
	sim::run_for(2000);
	CHECK(!mos.charge);
	CHECK(protect_alarms() & (1u << 9));
}


TEST(missing_sensor_raises_its_alarm)
{
	boot();
	CHECK(!(protect_alarms() & (1u << 22)));
	temps[1] = AUX_NO_SENSOR;
	sim::run_for(1000);
	CHECK(protect_alarms() & (1u << 22));
}


TEST(sensor_bypass_skips_battery_sensors_not_mos)
{
	boot();
	temps[0] = 750;			// battery over-temperature
	temps[1] = AUX_NO_SENSOR;
	sim::run_for(2000);	// two frames
	CHECK(!mos.charge);
	CHECK(protect_alarms() & (1u << 22));

	set_switch_word(1u << 1);	// Disable Temp. Sensor
	reload_settings();
	sim::run_for(1000);
	CHECK(mos.charge);
	CHECK(!(protect_alarms() & ((1u << 8) | (1u << 15) | (1u << 22))));
	CHECK(protect_temps_bypassed());

	temps[AUX_NTC_MOS] = 850;	// the MOS sensor still protects
	sim::run_for(2000);	// two frames
	CHECK(protect_alarms() & (1u << 1));
	CHECK(!mos.discharge);
}


TEST(discharge_mosfet_not_normal_after_30_s)
{
	set_setting(setting::DSG_ON, 0);
	boot();
	fake::current_ma = -1500;		// discharging with the MOSFETs off
	sim::run_for(29000);
	CHECK(!(protect_alarms() & (1u << 17)));
	sim::run_for(2000);
	CHECK(protect_alarms() & (1u << 17));
	fake::current_ma = 0;
	sim::run_for(2000);
	CHECK(protect_alarms() & (1u << 17));	// kept until reset
}


/* The system log (syslog.h) in the fake EEPROM */
namespace
{

uint32_t le32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}


/* Codes newest first, and checks what the app checks */
int log_codes(uint8_t *codes, int max)
{
	uint8_t f[SYSLOG_FRAME];
	CHECK(syslog_read(f));
	uint32_t c = le32(f);
	if (!c)
		return 0;
	CHECK(f[4] == (c - 1) % SYSLOG_RECORDS);
	int n = 0;
	for (uint32_t k = 0; k < c && k < SYSLOG_RECORDS && n < max; ++k) {
		const uint8_t *r = f + 5 + (c - 1 - k) % SYSLOG_RECORDS * 5;
		CHECK(le32(r) <= syslog_run_s());	// else the app lists nothing
		codes[n++] = r[4];
	}
	return n;
}

}


TEST(syslog_power_on_then_a_cell_ovp_and_its_release)
{
	boot();
	cell_mv[3] = 4250;		// over cell OVP 4200
	sim::run_for(1500);
	cell_mv[3] = 3300;
	sim::run_for(1500);
	uint8_t c[8];
	int n = log_codes(c, 8);
	CHECK(n == 3);
	CHECK(c[2] == ev::POWER_ON);
	CHECK(c[1] == ev::CELL_OVP + 3);
	CHECK(c[0] == ev::CELL_OVP_END);
}


TEST(syslog_switches_off_at_start_are_not_logged_later_ones_are)
{
	set_setting(setting::DSG_ON, 0);
	boot();
	uint8_t c[8];
	CHECK(log_codes(c, 8) == 1);
	set_setting(setting::DSG_ON, 1);
	reload_settings();
	CHECK(log_codes(c, 8) == 2);
	CHECK(c[0] == ev::DSG_SWITCH_ON);
}


TEST(watchdog_reset_keeps_discharge_off_until_switched_on)
{
	fake::unexpected_reset = true;
	boot(5000);
	CHECK(mos.charge);
	CHECK(!mos.discharge);
	CHECK_EQ(get_setting(setting::DSG_ON), 0u);
	CHECK(log_find("prot: watchdog or fault reset: discharge switch off until switched on") >= 0);
	uint8_t c[8];
	int n = log_codes(c, 8);
	bool logged = false;
	for (int k = 0; k < n; ++k)
		logged |= c[k] == ev::DSG_SWITCH_OFF;
	CHECK(logged);

	// The app turns it on: discharge back
	set_setting(setting::DSG_ON, 1);
	reload_settings();
	CHECK(sim::run_until(discharge_on, 2000));
}


TEST(syslog_short_circuit_and_lockout)
{
	boot();
	for (int k = 0; k < 5; ++k) {
		short_circuit();
		sim::run_for(100);
		short_gone();
		sim::run_until(discharge_on, 10000);
	}
	uint8_t c[16];
	int n = log_codes(c, 16);
	CHECK(n >= 3);
	CHECK(c[n - 1] == ev::POWER_ON);
	CHECK(c[n - 2] == ev::SCP);
	bool locked = false;
	for (int k = 0; k < n; ++k)
		locked = locked || c[k] == ev::SCP_LOCKED;
	CHECK(locked);
}


TEST(syslog_ring_wraps_and_stays_valid)
{
	boot();
	for (int k = 0; k < 120; ++k)
		syslog_event(ev::PRESET);
	uint8_t f[SYSLOG_FRAME];
	CHECK(syslog_read(f));
	CHECK(le32(f) == 121);
	CHECK(f[4] == 120 % SYSLOG_RECORDS);
	uint8_t c[60];
	CHECK(log_codes(c, 60) == SYSLOG_RECORDS);
}


TEST(syslog_run_clock_continues_past_the_newest_record)
{
	// As left: 3 records, the newest at 5000 s; run time saved 1000 s;
	// 7 starts
	eeprom[BOARD_SYSLOG_ADDR] = 3;
	eeprom[BOARD_SYSLOG_ADDR + 4] = 2;
	eeprom[BOARD_SYSLOG_ADDR + 5 + 2 * 5 + 0] = 5000 & 0xff;
	eeprom[BOARD_SYSLOG_ADDR + 5 + 2 * 5 + 1] = 5000 >> 8;
	eeprom[JK_DEVINFO_ADDR + 32] = 1000 & 0xff;
	eeprom[JK_DEVINFO_ADDR + 33] = 1000 >> 8;
	eeprom[JK_DEVINFO_ADDR + 36] = 7;
	boot();
	CHECK(syslog_run_s() > 5000);
	CHECK(syslog_power_ons() == 8);
	CHECK(eeprom[JK_DEVINFO_ADDR + 36] == 8);
	uint8_t c[8];
	CHECK(log_codes(c, 8) == 4);
	CHECK(c[0] == ev::POWER_ON);
}


TEST(syslog_power_off_logs_why_and_saves_the_run_clock)
{
	boot();
	sim::run_for(10000);
	power_off(ev::POWEROFF_BUTTON);
	sim::run_for(500);
	uint8_t c[8];
	CHECK(log_codes(c, 8) == 2);
	CHECK(c[0] == ev::POWEROFF_BUTTON);
	uint32_t saved = le32(eeprom + JK_DEVINFO_ADDR + 32);
	CHECK(saved >= 11 && saved <= syslog_run_s());
}


/* Charge limit (prot limit): written as the console does */
namespace
{

void limit_mv(uint16_t hi, uint16_t lo)
{
	uint8_t *p = eeprom + 0x3d0;
	p[0] = 0x5a;
	p[1] = (uint8_t)hi;
	p[2] = (uint8_t)(hi >> 8);
	p[3] = (uint8_t)lo;
	p[4] = (uint8_t)(lo >> 8);
	p[5] = (uint8_t)(p[1] + p[2] + p[3] + p[4]);
}


void limit_pct(uint8_t hi, uint8_t lo)
{
	uint8_t *p = eeprom + 0x3c0;
	p[0] = 0x5a;
	p[1] = hi;
	p[2] = lo;
	p[3] = (uint8_t)(hi + lo);
}


bool charge_on() { return mos.charge; }
bool charge_off() { return !mos.charge; }

}


/* As the app does it, through jk_write() (the code that writes setting
 * CHG_ON) and the reload ble.cpp asks for: the switch off, then on, each
 * time the limit has stopped charging */
namespace
{

void app_charge_switch(uint32_t on)
{
	jk::Command c {};
	for (int code = 0; code < 256; ++code) {
		const setting::AppRange *a = setting::app_range((uint8_t)code);
		if (a && a->n == setting::CHG_ON) {
			c.code = (uint8_t)code;
			break;
		}
	}
	CHECK(c.code);
	c.value = on;
	uint8_t changed;
	CHECK(jk_write(c, changed) == jk::ACK_OK);
	reload_settings();
}

}


uint32_t chg_switch() { return le32(eeprom + 1 + setting::CHG_ON * 4); }


TEST(charge_limit_mv_holds_after_5_s_and_lets_go_after_30_s)
{
	limit_mv(4100, 4000);
	boot();
	CHECK(mos.charge);
	cell_mv[2] = 4110;		// the highest cell over the limit
	uint32_t at = sim::now_ms;
	CHECK(sim::run_until(charge_off, 8000));
	CHECK(sim::now_ms - at >= 5000);
	CHECK(chg_switch() == 0);	// the switch, as the app shows it
	CHECK(log_find("charge limit 4100 mV: charge switch off") >= 0);
	cell_mv[2] = 4050;		// between: stays off
	sim::run_for(40000);
	CHECK(!mos.charge);
	cell_mv[2] = 3990;
	at = sim::now_ms;
	CHECK(sim::run_until(charge_on, 35000));
	CHECK(sim::now_ms - at >= 30000);
	CHECK(chg_switch() == 1);
}


TEST(charge_limit_mv_ignores_a_spike_and_a_short_sag)
{
	limit_mv(4100, 4000);
	boot();
	cell_mv[0] = 4150;		// 2 s over: not enough
	sim::run_for(2000);
	cell_mv[0] = 3300;
	sim::run_for(10000);
	CHECK(mos.charge);
	cell_mv[0] = 4150;
	CHECK(sim::run_until(charge_off, 8000));
	cell_mv[0] = 3950;		// a load's sag, 10 s: stays off
	sim::run_for(10000);
	cell_mv[0] = 4050;
	sim::run_for(30000);
	CHECK(!mos.charge);
}


TEST(charge_limit_soc)
{
	limit_pct(80, 60);
	fake::soc_pct = 79;
	boot();
	CHECK(mos.charge);
	fake::soc_pct = 80;
	CHECK(sim::run_until(charge_off, 2000));
	CHECK(chg_switch() == 0);
	fake::soc_pct = 61;
	sim::run_for(3000);
	CHECK(!mos.charge);
	fake::soc_pct = 60;
	CHECK(sim::run_until(charge_on, 2000));
	CHECK(chg_switch() == 1);
}


TEST(charge_limit_mv_wins_over_soc)
{
	limit_pct(50, 40);
	limit_mv(4100, 4000);
	fake::soc_pct = 90;		// over the SOC limit: not in use
	boot();
	sim::run_for(3000);
	CHECK(mos.charge);
}


/* At start, a limit reached already doesn't act: the saved switch stands
 * (set on by hand over the upper, before a reboot) */
TEST(charge_limit_at_start_keeps_the_saved_switch)
{
	limit_pct(80, 60);
	set_setting(setting::CHG_ON, 1);
	fake::soc_pct = 85;
	boot();
	sim::run_for(5000);
	CHECK(mos.charge);
	CHECK(chg_switch() == 1);
	fake::soc_pct = 59;		// under the lower, switch on: nothing to do
	sim::run_for(2000);
	CHECK(mos.charge);
	fake::soc_pct = 80;		// reached from under: off
	CHECK(sim::run_until(charge_off, 2000));
}


/* A limit just set acts at once, the SOC over it already */
TEST(charge_limit_set_acts_at_once)
{
	boot();
	fake::soc_pct = 85;
	sim::run_for(2000);
	char a0[] = "prot", a1[] = "limit", a2[] = "80", a3[] = "60";
	char *argv[] = { a0, a1, a2, a3 };
	protect_command(4, argv);
	CHECK(sim::run_until(charge_off, 2000));
	CHECK(chg_switch() == 0);
}

/* An unreadable EEPROM never turns a switch on: the last value read stays,
 * off until there is one */
TEST(switch_off_stays_off_when_the_eeprom_fails)
{
	set_setting(setting::DSG_ON, 0);
	boot();
	CHECK(!mos.discharge);
	CHECK(mos.charge);
	fake::eeprom_read_fail = true;
	reload_settings();
	sim::run_for(25000);		// past two 10 s rereads
	CHECK(!mos.discharge);
	CHECK(mos.charge);		// on, as last read
}


TEST(switches_off_until_the_eeprom_answers)
{
	fake::eeprom_read_fail = true;
	boot();
	sim::run_for(12000);
	CHECK(!mos.charge);
	CHECK(!mos.discharge);
	fake::eeprom_read_fail = false;
	reload_settings();
	CHECK(sim::run_until(discharge_on, 5000));
	CHECK(mos.charge);
}


/* prot measure off from the console (under hw_lock()) while a pass waits
 * for that lock: the pass mustn't switch anything on afterwards */
TEST(measure_off_while_a_pass_waits_for_the_lock)
{
	boot();
	CHECK(mos.charge && mos.discharge);
	hw_lock();			// the console's
	sim::run_for(600);		// a pass starts and waits for the lock
	char a0[] = "prot", a1[] = "measure", a2[] = "off";
	char *argv[] = { a0, a1, a2 };
	protect_command(3, argv);
	hw_unlock();
	sim::run_for(3000);
	CHECK(!mos.charge);
	CHECK(!mos.discharge);
	CHECK(log_find("didn't answer") < 0);
}


/* The header moves only after a record that took */
TEST(syslog_failed_record_write_keeps_the_header)
{
	boot();
	uint8_t c[8];
	CHECK(log_codes(c, 8) == 1);	// power on
	fake::eeprom_write_fail = true;
	syslog_event(ev::PRESET);
	fake::eeprom_write_fail = false;
	CHECK(log_codes(c, 8) == 1);
	CHECK(c[0] == ev::POWER_ON);
	syslog_event(ev::PRESET + 1);
	CHECK(log_codes(c, 8) == 2);
	CHECK(c[0] == ev::PRESET + 1);
	CHECK(c[1] == ev::POWER_ON);
}


/* OVP / UVP: two readings in a row; an invalid one between breaks the run.
 * Each run_for(500) is one pass */
TEST(ovp_uvp_need_consecutive_valid_readings)
{
	boot();
	cell_mv[3] = 4250;		// over OVP 4200
	sim::run_for(500);
	cell_mv[3] = 0;			// invalid
	sim::run_for(500);
	cell_mv[3] = 4250;
	sim::run_for(500);
	CHECK(!(protect_alarms() & (1u << 4)));
	sim::run_for(500);		// now two in a row
	CHECK(protect_alarms() & (1u << 4));

	cell_mv[3] = 3300;
	sim::run_for(1500);
	cell_mv[5] = 2700;		// under UVP 2800
	sim::run_for(500);
	cell_mv[5] = 0;
	sim::run_for(500);
	cell_mv[5] = 2700;
	sim::run_for(500);
	CHECK(!(protect_alarms() & (1u << 11)));
	sim::run_for(500);
	CHECK(protect_alarms() & (1u << 11));
}


/* Every setting keeps its last value through failed reads: a saved limit
 * isn't swapped for its default, the cell count doesn't "change" (no SOC
 * reset), the charge limit stays */
TEST(settings_kept_when_the_eeprom_fails)
{
	set_setting(setting::CELL_OVP, 4100);		// default 4200
	set_setting(setting::CELL_OVPR, 4000);
	set_setting(setting::CELL_COUNT, 6);		// default 8
	limit_mv(4050, 3950);
	for (int n = 6; n < 8; ++n)
		cell_mv[n] = 0;
	boot();
	CHECK(mos.charge);
	fake::eeprom_read_fail = true;
	reload_settings();
	sim::run_for(25000);
	CHECK(soc_resets == 0);
	CHECK(log_find("unreadable, kept") >= 0);
	cell_mv[2] = 4060;				// over the charge limit
	CHECK(sim::run_until(charge_off, 8000));
	cell_mv[2] = 4150;				// over OVP 4100 (not 4200)
	sim::run_for(1500);
	CHECK(protect_alarms() & (1u << 4));
}


/* Switched on by hand under the upper (the cell relaxed after the limit
 * switched off): charges to the upper again, then off */
TEST(charge_switch_on_under_the_upper_stops_at_the_upper)
{
	limit_mv(4100, 4000);
	boot();
	cell_mv[2] = 4110;
	CHECK(sim::run_until(charge_off, 8000));
	cell_mv[2] = 4050;		// relaxed
	sim::run_for(10000);
	CHECK(!mos.charge);		// relaxing isn't a switch on
	app_charge_switch(1);
	sim::run_for(600);
	CHECK(mos.charge);
	cell_mv[2] = 4110;		// the upper again: off
	CHECK(sim::run_until(charge_off, 8000));
	CHECK(chg_switch() == 0);
}


/* Switched on by hand over the upper: charges on, to full */
TEST(charge_switch_on_over_the_upper_stays_on)
{
	limit_mv(4100, 4000);
	boot();
	cell_mv[2] = 4110;
	CHECK(sim::run_until(charge_off, 8000));
	app_charge_switch(1);		// still over the upper
	sim::run_for(600);
	CHECK(mos.charge);
	cell_mv[2] = 4150;
	sim::run_for(60000);
	CHECK(mos.charge);
	CHECK(chg_switch() == 1);
}


/* The SOC limit: off at the upper, on by hand between (as the board:
 * 80 / 65, on at 68 %): stops at the upper again */
TEST(charge_switch_on_between_soc_stops_at_the_upper)
{
	limit_pct(80, 65);
	fake::soc_pct = 79;
	boot();
	fake::soc_pct = 80;
	CHECK(sim::run_until(charge_off, 3000));
	fake::soc_pct = 68;
	sim::run_for(3000);
	CHECK(!mos.charge);
	app_charge_switch(1);
	sim::run_for(2000);
	CHECK(mos.charge);
	fake::soc_pct = 80;
	CHECK(sim::run_until(charge_off, 3000));
	CHECK(chg_switch() == 0);
}


/* On by hand over the upper (to full), off by hand there: the lower
 * still switches on, and that charge stops at the upper */
TEST(charge_switch_off_over_the_upper_then_the_lower_switches_on)
{
	limit_pct(80, 65);
	fake::soc_pct = 79;
	boot();
	fake::soc_pct = 80;
	CHECK(sim::run_until(charge_off, 3000));
	app_charge_switch(1);		// over the upper: to full
	fake::soc_pct = 95;
	sim::run_for(3000);
	CHECK(mos.charge);
	app_charge_switch(0);		// off by hand over the upper
	sim::run_for(2000);
	CHECK(!mos.charge);
	fake::soc_pct = 70;		// between: stays off
	sim::run_for(3000);
	CHECK(!mos.charge);
	fake::soc_pct = 65;		// the lower: on
	CHECK(sim::run_until(charge_on, 3000));
	CHECK(chg_switch() == 1);
	fake::soc_pct = 80;		// and off at the upper
	CHECK(sim::run_until(charge_off, 3000));
}


/* The setter the JK extension writes through: range checked, acts at
 * once, the state readable */
TEST(charge_limit_setter_and_state)
{
	fake::soc_pct = 85;
	boot();
	CHECK(!protect_charge_limit_valid(LIMIT_SOC, 80, 80));
	CHECK(!protect_charge_limit_valid(LIMIT_SOC, 101, 60));
	CHECK(!protect_charge_limit_valid(LIMIT_MV, 4600, 4000));
	CHECK(!protect_charge_limit_valid(LIMIT_MV, 4100, 1900));
	CHECK(!protect_set_charge_limit(LIMIT_SOC, 0, 0));
	CHECK(protect_set_charge_limit(LIMIT_SOC, 80, 65));
	CHECK(sim::run_until(charge_off, 2000));
	ChargeLimitState st;
	protect_charge_limit_state(st);
	CHECK_EQ(st.kind, LIMIT_SOC);
	CHECK_EQ(st.upper_pct, 80);
	CHECK_EQ(st.lower_pct, 65);
	CHECK(st.upper_reached);
	CHECK(protect_set_charge_limit(LIMIT_MV, 4100, 4000));
	sim::run_for(1000);
	protect_charge_limit_state(st);
	CHECK_EQ(st.kind, LIMIT_MV);
	CHECK_EQ(st.upper_mv, 4100);
	CHECK_EQ(st.upper_pct, 0);
	CHECK(protect_set_charge_limit(LIMIT_OFF, 0, 0));
	sim::run_for(1000);
	protect_charge_limit_state(st);
	CHECK_EQ(st.kind, LIMIT_OFF);
}


/* Off by hand under the lower, on again by hand: to the upper */
TEST(charge_switch_off_and_on_under_the_lower_stops_at_the_upper)
{
	limit_pct(80, 65);
	fake::soc_pct = 60;
	boot();
	CHECK(mos.charge);
	app_charge_switch(0);
	sim::run_for(3000);
	CHECK(!mos.charge);		// the user's: stays off under the lower
	app_charge_switch(1);
	sim::run_for(2000);
	CHECK(mos.charge);
	fake::soc_pct = 80;
	CHECK(sim::run_until(charge_off, 3000));
}


/* Off by hand between: stays off until the lower, then on */
TEST(charge_switch_off_between_until_the_lower)
{
	limit_pct(80, 60);
	fake::soc_pct = 70;
	boot();
	CHECK(mos.charge);
	app_charge_switch(0);
	sim::run_for(2000);
	CHECK(!mos.charge);
	fake::soc_pct = 61;
	sim::run_for(3000);
	CHECK(!mos.charge);
	fake::soc_pct = 60;
	CHECK(sim::run_until(charge_on, 2000));
	CHECK(chg_switch() == 1);
}


/* The SOC limit after a hand switch on at the upper: charges on to full,
 * the upper acts again after the lower */
TEST(charge_switch_soc_limit_cycle)
{
	limit_pct(80, 70);
	fake::soc_pct = 79;
	boot();
	fake::soc_pct = 80;
	CHECK(sim::run_until(charge_off, 3000));
	app_charge_switch(1);
	fake::soc_pct = 95;
	sim::run_for(5000);
	CHECK(mos.charge);
	fake::soc_pct = 70;		// lower, already on
	sim::run_for(2000);
	CHECK(mos.charge);
	fake::soc_pct = 80;
	CHECK(sim::run_until(charge_off, 2000));
}


/* Off and on by hand at the upper: the switch is the user's */
TEST(app_charge_switch_off_on_at_the_upper)
{
	limit_mv(4100, 4000);
	boot();
	cell_mv[2] = 4110;
	CHECK(sim::run_until(charge_off, 8000));
	for (int round = 0; round < 3; ++round) {
		app_charge_switch(0);
		sim::run_for(2000);
		CHECK(!mos.charge);
		app_charge_switch(1);
		sim::run_for(600);
		CHECK(mos.charge);
		sim::run_for(20000);
		CHECK(mos.charge);
	}
}


/* charge / discharge on|off on the console: the app's switches */
namespace
{

void console_switch(const char *what, const char *on)
{
	char a0[16], a1[8];
	strcpy(a0, what);
	strcpy(a1, on);
	char *argv[] = { a0, a1 };
	hw_lock();			// as the console runs it
	protect_switch_command(2, argv);
	hw_unlock();
}

}


TEST(console_charge_discharge_switches)
{
	boot();
	CHECK(mos.charge && mos.discharge);
	console_switch("charge", "off");
	CHECK(sim::run_until(charge_off, 1000));
	CHECK(chg_switch() == 0);
	console_switch("discharge", "off");
	CHECK(sim::run_until(discharge_off, 1000));
	CHECK(le32(eeprom + 1 + setting::DSG_ON * 4) == 0);
	console_switch("charge", "on");
	CHECK(sim::run_until(charge_on, 1000));
	console_switch("discharge", "on");
	CHECK(sim::run_until(discharge_on, 2000));
	CHECK(log_find("charge switch set on (console)") >= 0);
}


TEST(syslog_aux_lost_and_restored_not_at_power_on)
{
	boot();
	sim::run_for(5000);
	uint8_t c[8];
	CHECK(log_codes(c, 8) == 1);		// power on only
	aux_ok = false;
	sim::run_for(2000);
	CHECK(log_codes(c, 8) == 2);
	CHECK(c[0] == ev::AUX_LOST);
	sim::run_for(5000);
	CHECK(log_codes(c, 8) == 2);		// once per outage
	aux_ok = true;
	sim::run_for(1500);
	CHECK(log_codes(c, 8) == 3);
	CHECK(c[0] == ev::AUX_BACK);
}
