#include <stdio.h>
#include <string.h>
#include <FreeRTOS.h>
#include <task.h>

#include "aux.h"
#include "settings.h"
#include "board.h"
#include "balance.h"
#include "ble.h"
#include "ble_uart.h"
#include "calib.h"
#include "cells.h"
#include "console.h"
#include "soc.h"
#include "eeprom.h"
#include "log.h"
#include "jk_protocol.h"
#include "jk_frames.h"
#include "jk_write.h"
#include "mosfet.h"
#include "precharge.h"
#include "protect.h"
#include "rs485.h"
#include "update.h"
#include "shiftreg.h"
#include "syslog.h"

#define CELL_INFO_PERIOD pdMS_TO_TICKS(1000)
/* Input stopped this long in the middle of a command or a console line:
 * dropped. Both come in one go (a 20-byte write, a sent line) */
#define RX_STALE_MS 5000

static uint8_t frame[jk::FRAME_LEN];
static uint8_t counter;


static void log_hex(const char *what, const uint8_t *b)
{
	char hex[jk::COMMAND_LEN * 2 + 1];
	static const char digit[] = "0123456789abcdef";
	for( int i = 0; i < jk::COMMAND_LEN; ++i ) {
		hex[i * 2] = digit[b[i] >> 4];
		hex[i * 2 + 1] = digit[b[i] & 15];
	}
	hex[jk::COMMAND_LEN * 2] = 0;
	log_printf("%s %s", what, hex);
}



static void send_ack(uint8_t result)
{
	uint8_t ack[jk::COMMAND_LEN];
	jk::build_ack(ack, result);
	ble_uart_write(ack, sizeof ack);
}


static void send_frame()
{
	ble_uart_write(frame, jk::FRAME_LEN);
	ble_uart_frame_done();
	++counter;
}


/* protect_switch_changes() as of the last frame 01 sent */
static uint32_t switches_sent;


static void send_settings()
{
	switches_sent = protect_switch_changes();
	jk_frame_settings(frame, counter);
	send_frame();
}


static void send_ext_settings()
{
	ChargeLimitState st;
	protect_charge_limit_state(st);
	jk::ExtSettings e;
	e.limit_kind = st.kind;
	e.upper_pct = st.upper_pct;
	e.lower_pct = st.lower_pct;
	e.upper_mv = st.upper_mv;
	e.lower_mv = st.lower_mv;
	e.mv_min = LIMIT_MV_MIN;
	e.mv_max = LIMIT_MV_MAX;
	e.upper_reached = st.upper_reached;
	e.lower_reached = st.lower_reached;
	e.armed = st.armed;
	BalanceMode m;
	balance_mode(m, e.pack);
	e.bal_when = m.when;
	e.bal_idle_ma = m.idle_ma;
	e.bal_settle_s = m.settle_s;
	balance_force_state(e.force, e.force_wait, e.force_ended);
	jk::build_ext_settings(frame, counter, e);
	send_frame();
}


static void send_ext_current_cal()
{
	static jk::ExtCurrentCal c;	// big for the stack; the BLE task's only
	c = {};
	CalPoint p[CAL_TABLE_MAX];
	hw_lock();
	c.share = calib_share();
	c.ratio = calib_ratio();
	c.jk_factory = calib_jk_factory();
	c.builtin = calib_builtin();
	for (int d = 0; d < 2; ++d) {
		c.dir[d].n = (uint8_t)calib_table_get(d == 0, p, c.dir[d].src);
		c.dir[d].user = calib_table_user(d == 0);
		c.dir[d].factory = calib_table_factory(d == 0);
		for (int k = 0; k < c.dir[d].n; ++k) {
			c.dir[d].c10[k] = p[k].c10;
			c.dir[d].ma[k] = p[k].ma;
		}
	}
	hw_unlock();
	AuxCurrent a;
	int16_t t[AUX_NTC];
	uint32_t seq = 0;
	aux_temps(t, &seq);
	c.seq = (uint8_t)seq;
	c.valid = aux_current(a);
	if (c.valid) {
		c.dir[0].counts = a.charge_raw;
		c.dir[1].counts = a.discharge_raw;
		c.ma = a.ma;
		c.raw_ma = a.ma >= 0 ? (int32_t)calib_counts_ma(true, a.charge_raw)
			: -(int32_t)calib_counts_ma(false, a.discharge_raw);
	}
	jk::build_ext_current_cal(frame, counter, c);
	send_frame();
}


/* The current tables' extension writes, ids 6..12 */
static uint8_t ext_write_cal(const jk::Command &cmd)
{
	uint8_t id = jk::ext_write_id(cmd);
	uint32_t v = cmd.value;
	const char *why = "direction 0 or 1";
	bool ok = false, charge = !(v & 0xff);
	hw_lock();
	if (id == jk::EXT_SET_CAL_EDIT) {
		if ((v & ~0x100u) <= 1) {
			calib_edit_begin(charge, v & 0x100);
			ok = true;
		}
	} else if (id == jk::EXT_SET_CAL_POINT) {
		ok = calib_edit_point(jk::ext_write_second(cmd), v, why);
	} else if (id == jk::EXT_SET_CAL_DELETE) {
		ok = calib_edit_delete(v, why);
	} else if (id == jk::EXT_SET_CAL_SHARE) {
		ok = calib_share_set(v, why);
	} else if (v <= 1) {
		if (id == jk::EXT_SET_CAL_SAVE)
			ok = calib_edit_save(charge, why);
		else if (id == jk::EXT_SET_CAL_OFF)
			ok = calib_table_off(charge, why);
		else
			ok = calib_table_copy(charge, why);
	}
	hw_unlock();
	if (!ok)
		log_printf("JK: extension write %u: %s", id, why);
	return ok ? jk::ACK_OK : jk::ACK_FAILED;
}


/* An extension write (docs/protocol.md): the acknowledgement's result */
static uint8_t ext_write(const jk::Command &cmd)
{
	uint8_t id = jk::ext_write_id(cmd);
	uint32_t v = cmd.value;
	if (id == jk::EXT_SET_BAL_WHEN || id == jk::EXT_SET_BAL_IDLE_MA || id == jk::EXT_SET_BAL_SETTLE_S) {
		BalanceMode m;
		uint8_t pack;
		balance_mode(m, pack);
		uint16_t v16 = v > 0xffff ? 0xffff : (uint16_t)v;
		if (id == jk::EXT_SET_BAL_WHEN)
			m.when = v > 0xff ? 0 : (uint8_t)v;
		else if (id == jk::EXT_SET_BAL_IDLE_MA)
			m.idle_ma = v16;
		else
			m.settle_s = v16;
		if (!balance_mode_valid(m)) {
			log_printf("JK: extension write %u: %lu out of range", id, (unsigned long)v);
			return jk::ACK_FAILED;
		}
		hw_lock();
		bool ok = balance_set_mode(m);
		hw_unlock();
		return ok ? jk::ACK_OK : jk::ACK_FAILED;
	}
	if (id == jk::EXT_SET_BAL_FORCE) {
		const char *why = "0 or 1";
		hw_lock();
		bool ok = v <= 1 && balance_force(v, why);
		hw_unlock();
		if (!ok)
			log_printf("JK: extension write %u: %s", id, why);
		return ok ? jk::ACK_OK : jk::ACK_FAILED;
	}
	if (id >= jk::EXT_SET_CAL_EDIT && id <= jk::EXT_SET_CAL_COPY)
		return ext_write_cal(cmd);
	uint8_t kind;
	uint16_t hi = 0, lo = 0;
	switch (id) {
	case jk::EXT_SET_LIMIT_OFF:
		kind = LIMIT_OFF;
		break;
	case jk::EXT_SET_LIMIT_SOC:
		kind = LIMIT_SOC;
		hi = v & 0xff;
		lo = v >> 8 & 0xff;
		break;
	case jk::EXT_SET_LIMIT_MV:
		kind = LIMIT_MV;
		hi = v & 0xffff;
		lo = v >> 16;
		break;
	default:
		log_printf("JK: extension write, unknown id %u", id);
		return jk::ACK_UNKNOWN;
	}
	if (!protect_charge_limit_valid(kind, hi, lo)) {
		log_printf("JK: extension write %u: %u / %u out of range", id, hi, lo);
		return jk::ACK_FAILED;
	}
	hw_lock();
	bool ok = protect_set_charge_limit(kind, hi, lo);
	hw_unlock();
	return ok ? jk::ACK_OK : jk::ACK_FAILED;
}


static void send_cell_info()
{
	jk_frame_cell_info(frame, counter);
	send_frame();
}


static volatile bool powered = true;
static volatile bool link_dropped;
/* Bytes the module sends as it powers up are noise: dropped for this long,
 * or a stray line runs as a console command and turns the log on, and the
 * log text then breaks the first app connection */
#define POWER_ON_QUIET_MS 1500
static volatile bool quiet = true;
static volatile TickType_t quiet_from;
/* As the original (FUN_08002308): "AT" to the module after it powers on.
 * Needed: switched on alone (power save), the module passes none of the
 * JK app's data until the MCU has sent it something, and the app's first
 * connection fails (docs/hardware.md). An answer would fall in the quiet
 * window and be logged with the dropped bytes (none came in the test).
 * Not at boot: after a reset a phone may still be connected */
#define AT_AFTER_MS 300
static volatile bool at_due;
/* The module's name is due (name_run(), below) */
static volatile bool name_due = true;
static volatile bool name_wait_next;

void ble_set_power(bool on)
{
	// Not under hw_lock(): the balancer holds it for up to a second per
	// burst, which made the button lag. shiftreg_set_keep() is atomic
	uint32_t k = shiftreg_keep();
	if( !on )
		ble_uart_pins(false);	// first: nothing feeds the module once off
	shiftreg_set_keep(on ? k | SR_BT_POWER : k & ~SR_BT_POWER);
	if( on ) {
		vTaskDelay(pdMS_TO_TICKS(20));	// its supply up before the UART drives it
		ble_uart_pins(true);
	}
	powered = on;
	if( on ) {
		quiet_from = xTaskGetTickCount();
		quiet = true;
		at_due = true;
		name_due = true;
		name_wait_next = false;
	}
	link_dropped = true;
	log_printf("ble: module power %s", on ? "on" : "off");
}


bool ble_powered()
{
	return powered;
}


/* A 300-byte frame from the app: the settings import (jk_write.h) */
/*
 * The module's advertised name, as the original: "AT" first, an "OK"
 * within NAME_ANSWER_MS means no phone is connected (the module answers
 * only then, otherwise the bytes go to the phone), then AT+NAME<name>.
 * Due at boot, when the module powers on and after the app renames it;
 * tried once the line has been quiet NAME_QUIET_MS, again NAME_RETRY_MS
 * later while a phone is connected. Only printable bytes are taken as
 * the module's answer: the app's commands (0xAA ...) still get through
 */
#define NAME_QUIET_MS  2000
#define NAME_ANSWER_MS 150
#define NAME_RETRY_MS  30000
static enum : uint8_t { NAME_IDLE, NAME_PROBE, NAME_SET } name_step;
static TickType_t name_deadline, name_next;
static char at_line[24];
static uint8_t at_len;
static char name_sent[17];


static void name_send()
{
	char src[16];
	jk_frames_device_name(src);
	size_t n = 0;
	while (n < 16 && src[n] >= ' ' && src[n] < 0x7f)
		++n;
	memcpy(name_sent, src, n);
	name_sent[n] = 0;
	static const char at[] = "AT+NAME";
	ble_uart_write((const uint8_t *)at, sizeof at - 1);
	ble_uart_write((const uint8_t *)name_sent, n);
	ble_uart_write((const uint8_t *)"\r\n", 2);
}


/* Text that wasn't the module's answer: the console's (a phone types
 * while it waits; then the module doesn't answer at all) */
static void name_pass_on(bool line_end)
{
	for (uint8_t i = 0; i < at_len; ++i)
		console_feed(at_line[i]);
	if (line_end)
		console_feed('\r');
	at_len = 0;
}


/* No answer from the module (a phone is connected): again NAME_RETRY_MS
 * later */
static void name_give_up(TickType_t now)
{
	if (name_step == NAME_SET)
		log_printf("ble: no answer to AT+NAME, again later");
	name_step = NAME_IDLE;
	name_pass_on(false);
	name_next = now + pdMS_TO_TICKS(NAME_RETRY_MS);
	name_wait_next = true;
}


/* A byte while an answer is awaited: true if it was taken (the module's
 * answer, or a line passed on to the console). The answer to AT: "OK";
 * to AT+NAME: an empty line (both boards' modules) or "OK..." (QEMU's).
 * Any other line is the console's, typed meanwhile (QEMU's harness: the
 * module and the phone on one line) */
static bool name_capture(uint8_t c)
{
	static bool after_cr;
	if (c == '\n' && after_cr) {
		after_cr = false;
		return true;			// \r\n: one line end
	}
	after_cr = false;
	if (name_step == NAME_IDLE)
		return false;
	if (c != '\r' && c != '\n') {
		// Not text: a phone's data (app frames start AA 55: the 'U' must
		// not be taken as the module's answer), so no answer is coming
		if (c < ' ' || c > '~') {
			name_give_up(xTaskGetTickCount());
			return false;
		}
		if (at_len == sizeof at_line - 1)
			name_pass_on(false);	// too long for an answer
		at_line[at_len++] = (char)c;
		return true;
	}
	after_cr = c == '\r';
	at_line[at_len] = 0;
	bool ok = !strncmp(at_line, "OK", 2);
	if (name_step == NAME_PROBE) {
		if (!at_len)
			return true;		// an empty line: wait on
		if (strcmp(at_line, "OK")) {
			name_pass_on(true);	// not the answer: the console's; wait on
			return true;
		}
		at_len = 0;
		name_send();
		name_step = NAME_SET;
		name_deadline = xTaskGetTickCount() + pdMS_TO_TICKS(NAME_ANSWER_MS * 2);
		return true;
	}
	if (at_len && !ok) {
		name_pass_on(true);		// the console's; wait on
		return true;
	}
	at_len = 0;
	log_printf("ble: module named \"%s\" (it answered \"%s\")", name_sent, at_line);
	name_step = NAME_IDLE;
	name_due = false;
	return true;
}


/* Before each wait: an answer's deadline, or the next try */
static void name_run(TickType_t last_rx, bool busy, TickType_t &wait)
{
	TickType_t now = xTaskGetTickCount();
	auto until = [&](TickType_t t) {
		int32_t left = (int32_t)(t - now);
		if (left < 0)
			left = 0;
		if ((TickType_t)left < wait)
			wait = (TickType_t)left;
	};
	if (name_step != NAME_IDLE) {
		if ((int32_t)(now - name_deadline) < 0) {
			until(name_deadline);
			return;
		}
		name_give_up(now);	// no OK to AT: a phone is connected
	}
	if (!name_due || !powered || at_due || busy)
		return;
	if (name_wait_next && (int32_t)(now - name_next) < 0) {
		until(name_next);
		return;
	}
	TickType_t calm = quiet_from + pdMS_TO_TICKS(POWER_ON_QUIET_MS);
	if ((int32_t)(last_rx + pdMS_TO_TICKS(NAME_QUIET_MS) - calm) > 0)
		calm = last_rx + pdMS_TO_TICKS(NAME_QUIET_MS);
	if ((int32_t)(now - calm) < 0) {
		until(calm);
		return;
	}
	name_wait_next = false;
	static const uint8_t at[] = { 'A', 'T', '\r', '\n' };
	ble_uart_write(at, sizeof at);
	name_step = NAME_PROBE;
	name_deadline = now + pdMS_TO_TICKS(NAME_ANSWER_MS);
	until(name_deadline);
}


static void import_frame(const uint8_t *f)
{
	if( log_live() ) {
		log_set_live(false);	// a JK client: no log text in its stream
		console_reset();
		log_printf("JK client, console detached");
	}
	log_printf("JK: rx frame 0x%02x, 300 bytes", f[4]);
	if (READONLY) {
		log_printf("JK: import refused, read-only build");
		send_ack(jk::ACK_FAILED);
		return;
	}
	uint8_t changed;
	uint8_t r = jk_import(f, changed);
	send_ack(r);
	if( r == jk::ACK_OK && changed ) {
		jk_frames_reread();
		if( changed & JK_CHANGED_SETTINGS )
			protect_reload();
	}
}


static void ble_task(void *)
{
	jk::CommandParser parser;
	jk::FrameParser frames(frame);	// the settings import, into the send buffer
	bool streaming = false;
	TickType_t next_cells = 0;
	uint8_t dropped_bytes[12];
	uint32_t dropped = 0, dropped_total = 0;
	quiet_from = xTaskGetTickCount();	// the module powered up with the board
	TickType_t last_rx = 0;

	for( ;; ) {
		if( link_dropped ) {
			// Module power switched: whoever was connected is gone
			link_dropped = false;
			streaming = false;
			parser = jk::CommandParser();
			frames.drop();
			console_reset();
			log_set_live(false);
		}
		// RS485 (rs485.h): served here, in the send buffer, unless a
		// frame is coming into it
		if (!frames.busy())
			rs485_poll(frame, counter);
		TickType_t wait = portMAX_DELAY;
		if( frames.busy() ) {
			wait = pdMS_TO_TICKS(100);	// the rest of a frame, or the stale check
		} else if( streaming ) {
			int32_t left = (int32_t)(next_cells - xTaskGetTickCount());
			wait = left > 0 ? left : 0;
		}
		// The button task can start the window while this one waits: look
		// again at least every 100 ms while an AT is due
		if( at_due ) {
			int32_t left = (int32_t)(quiet_from + pdMS_TO_TICKS(AT_AFTER_MS) - xTaskGetTickCount());
			if( left <= 0 ) {
				at_due = false;
				static const uint8_t at[] = { 'A', 'T', '\r', '\n' };
				ble_uart_write(at, sizeof at);
				log_printf("ble: AT sent to the module");
				continue;
			}
			if( (TickType_t)left < wait )
				wait = (TickType_t)left;
		} else if( !powered && wait > pdMS_TO_TICKS(100) )
			wait = pdMS_TO_TICKS(100);
		uint32_t watch = console_watch_wait();
		if (watch < wait)
			wait = watch;
		TickType_t rs = rs485_wait();
		if (rs < wait)
			wait = rs;
		name_run(last_rx, frames.busy() || parser.busy(), wait);

		uint8_t buf[32];
		size_t n = ble_uart_read(buf, sizeof(buf), wait);
		// Receive errors, logged as they come. Module off: its line pulled
		// down reads as a break, not counted
		static BleUartErrors uart_seen;
		BleUartErrors ue;
		ble_uart_errors(ue);
		if (powered && (ue.overrun != uart_seen.overrun || ue.framing != uart_seen.framing
		    || ue.noise != uart_seen.noise || ue.full != uart_seen.full))
			log_printf("ble: uart errors: overrun %lu, framing %lu, noise %lu, buffer full %lu",
				(unsigned long)ue.overrun, (unsigned long)ue.framing, (unsigned long)ue.noise,
				(unsigned long)ue.full);
		uart_seen = ue;
		if( !powered )
			continue;	// module off: the line is only pulled down
		// A frame stopped short holds the cell info back (it's received
		// into the send buffer): dropped once the link is quiet, bytes or not
		if (frames.busy() && xTaskGetTickCount() - last_rx > pdMS_TO_TICKS(RX_STALE_MS)) {
			log_printf("JK: unfinished frame dropped (%d bytes)", frames.pending());
			frames.drop();
		}
		if (n) {
			// An unfinished command or console line after a quiet link: it
			// stopped short (a byte lost, a client gone), forget it rather
			// than glue the next input to it. A command or a line comes in
			// one go, within ms
			TickType_t now = xTaskGetTickCount();
			if (now - last_rx > pdMS_TO_TICKS(RX_STALE_MS)) {
				if (int k = parser.pending()) {
					parser.drop();
					log_printf("JK: unfinished command dropped (%d bytes)", k);
				}
				if (int k = console_drop_line())
					log_printf("console: unfinished line dropped (%d chars)", k);
			}
			last_rx = now;
		}
		console_watch_run();

		// The window is judged by when the bytes came: ble_set_power() can
		// start it while this task waits with no timeout
		if( quiet ) {
			bool in_window = xTaskGetTickCount() - quiet_from < pdMS_TO_TICKS(POWER_ON_QUIET_MS);
			if( in_window ) {
				for( size_t i = 0; i < n && dropped < sizeof dropped_bytes; ++i )
					dropped_bytes[dropped++] = buf[i];
				dropped_total += n;
				continue;
			}
			quiet = false;
			parser = jk::CommandParser();
			frames.drop();
			console_reset();
			if( dropped_total ) {
				char hex[3 * sizeof dropped_bytes + 1];
				for( uint32_t i = 0; i < dropped; ++i )
					snprintf(hex + 3 * i, 4, " %02x", dropped_bytes[i]);
				hex[3 * dropped] = 0;
				log_printf("ble: dropped %lu bytes from the module at power-on:%s",
					(unsigned long)dropped_total, hex);
			}
			dropped = dropped_total = 0;
		}

		for( size_t i = 0; i < n; ++i ) {
			if (name_capture(buf[i]))
				continue;
			// The app's 300-byte frames (settings import) first, unless a
			// command is coming in: its bytes are never a frame's
			uint8_t seq[5];
			int ns = 0;
			if( !parser.busy() ) {
				jk::FrameParser::Result fr = frames.feed(buf[i]);
				ns = frames.take_back(seq);
				if( fr == jk::FrameParser::DONE ) {
					import_frame(frames.frame());
					continue;	// a frame ends with its last byte: nothing given back
				}
				if( frames.take_bad() )
					log_printf("JK: frame from the app with a bad checksum");
				if( fr == jk::FrameParser::NOT_OURS )
					seq[ns++] = buf[i];
			} else {
				seq[ns++] = buf[i];
			}
			for( int s = 0; s < ns; ++s ) {
			uint8_t c = seq[s];
			// JK commands and console text share the link: bytes of a
			// command (it starts with 0xAA) never reach the console
			jk::Command cmd;
			bool in_command = parser.busy();
			if( !parser.feed(c, cmd) ) {
				uint8_t bad[jk::COMMAND_LEN];
				if( parser.take_bad(bad) )
					log_hex("JK: bad checksum", bad);
				if( !in_command && !parser.busy() )
					console_feed(c);
				continue;
			}

			// A JK client (app, jkmonitor) is talking: no log text in its stream
			if( log_live() ) {
				// Off first: the note must not go into the client's stream,
				// the iPhone app wants the reply's header first
				log_set_live(false);
				console_reset();	// a watch too
				log_printf("JK client, console detached");
			}

			log_hex("JK: rx", cmd.raw);
			if( cmd.code == jk::CMD_DEVICE_INFO ) {
				log_printf("JK: device info");
				jk_frame_device_info(frame, counter);
				send_frame();
				send_ack(jk::ACK_OK);
			} else if( cmd.code == jk::CMD_CELL_INFO ) {
				log_printf("JK: cell info stream on");
				// As the original: settings, device info 5 ms later, then
				// the acknowledgement; cell info follows every second
				send_settings();
				vTaskDelay(pdMS_TO_TICKS(5));
				jk_frame_device_info(frame, counter);
				send_frame();
				streaming = true;
				next_cells = xTaskGetTickCount();
				send_ack(jk::ACK_OK);
			} else if (cmd.code == 0xa1) {
				// The system log (syslog.h): the frame, then the ack
				uint8_t log[SYSLOG_FRAME];
				hw_lock();
				bool ok = syslog_read(log);
				hw_unlock();
				if (ok) {
					jk::build_syslog(frame, counter, log);
					send_frame();
				}
				log_printf("JK: system log%s", ok ? "" : ": EEPROM read failed");
				send_ack(ok ? jk::ACK_OK : jk::ACK_FAILED);
			} else if (cmd.code == jk::CMD_EXT_INFO) {
				// Extension: tells an app it's this firmware (the stock one
				// answers ACK_UNKNOWN)
				log_printf("JK: extension info");
				jk::ExtInfo info;
				info.caps = jk::EXT_CAPS;
				info.build = __DATE__ " " __TIME__;
				info.cells = BOARD_CELLS;
				jk::build_ext_info(frame, counter, info);
				send_frame();
				send_ack(jk::ACK_OK);
			} else if (cmd.code == jk::CMD_EXT_SETTINGS) {
				log_printf("JK: extension settings");
				send_ext_settings();
				send_ack(jk::ACK_OK);
			} else if (cmd.code == jk::CMD_EXT_CURRENT_CAL) {
				send_ext_current_cal();	// polled: no log
				send_ack(jk::ACK_OK);
			} else if (cmd.code == jk::CMD_EXT_WRITE) {
				uint8_t r = ext_write(cmd);
				send_ack(r);
			} else if( cmd.code == 0xff ) {
				// As the original: into the bootloader for an update
				send_ack(jk::ACK_OK);
				update_enter();
			} else if (READONLY) {
				// Read-only build: no app writes (calibration would also
				// measure the cells through the 595, unknown here)
				log_printf("JK: write 0x%02x refused, read-only build", cmd.code);
				send_ack(jk::ACK_FAILED);
			} else {
				uint8_t changed;
				uint8_t r = jk_write(cmd, changed);
				send_ack(r);
				if (cmd.code == 0x9b && r == jk::ACK_OK) {
					name_due = true;	// once no phone is connected
					name_wait_next = false;
				}
				if( changed ) {
					jk_frames_reread();
					if( changed & JK_CHANGED_SETTINGS )
						protect_reload();
				}
			}
			}
		}

		// Not while a frame comes in: it's received into the send buffer
		if( streaming && !frames.busy() && (int32_t)(xTaskGetTickCount() - next_cells) >= 0 ) {
			// A switch changed (charge limit, console): frame 01 again,
			// the app shows the switches from it
			if (protect_switch_changes() != switches_sent) {
				log_printf("JK: charge / discharge switch changed, settings again");
				send_settings();
			}
			send_cell_info();
			next_cells += CELL_INFO_PERIOD;
			// Fell behind (long command burst): don't send the missed ones
			if( (int32_t)(xTaskGetTickCount() - next_cells) >= 0 )
				next_cells = xTaskGetTickCount() + CELL_INFO_PERIOD;
		}
	}
}


void ble_name_changed()
{
	name_due = true;	// once no phone is connected
	name_wait_next = false;
}


void ble_start()
{
	ble_uart_init();
	xTaskCreate(ble_task, "ble", 512, nullptr, 2, nullptr);
}
