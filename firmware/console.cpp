#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include <libopencm3/cm3/scb.h>

#include <FreeRTOS.h>
#include <task.h>

#include "ble_uart.h"
#include "buzzer.h"
#include "console.h"
#include "soc.h"
#include "format.h"
#include "aux.h"
#include "button.h"
#include "balance.h"
#include "calib.h"
#include "cells.h"
#include "eeprom.h"
#if HWSCAN
#include "i2cscan.h"
#endif
#include "adc.h"
#include "log.h"
#include "status.h"
#include "syslog.h"
#include "mosfet.h"
#include "protect.h"
#if HWSCAN
#include "scan.h"
#endif
#include "shiftreg.h"
#include "update.h"

#define CMD_MAX 64
#define MAX_TASKS 12	// 8 now: one more and "tasks" listed none

uint32_t console_scratch[CONSOLE_SCRATCH / 4];

static char cmd[CMD_MAX];
static size_t cmd_len;

/* watch: a command run again every period until any input */
#define WATCH_MIN_MS 500
#define WATCH_MAX_MS 3600000
static char watch_cmd[CMD_MAX];
static uint32_t watch_ms;		// 0: not watching
static TickType_t watch_next;

static void execute(char *line);


#define out console_printf

/* While a watch redraws: each line cleared to its end as it's written
 * over the last run's (no clearing the screen first: no flashing) */
static bool redraw;

static void write_text(const char *s, size_t n)
{
	if (!redraw) {
		ble_uart_write((const uint8_t *)s, n);
		return;
	}
	static const char eol[] = "\x1b[K\r\n";
	size_t from = 0;
	for (size_t k = 0; k < n; ++k) {
		if (s[k] != '\n')
			continue;
		size_t end = k > from && s[k - 1] == '\r' ? k - 1 : k;
		ble_uart_write((const uint8_t *)s + from, end - from);
		ble_uart_write((const uint8_t *)eol, sizeof eol - 1);
		from = k + 1;
	}
	ble_uart_write((const uint8_t *)s + from, n - from);
}


void console_printf(const char *fmt, ...)
{
	char line[192];		// longer is cut: long text goes through console_puts
	va_list args;
	va_start(args, fmt);
	size_t n = vformat(line, sizeof(line), fmt, args);
	va_end(args);

	write_text(line, n);
}


void console_puts(const char *s)
{
	write_text(s, strlen(s));
}


static void cmd_help(int, char **)
{
	console_puts("help             this list\r\n"
	    "log              log so far, then live\r\n"
	    "quiet            stop the live log\r\n");
#if READONLY
	console_puts("read-only build: no EEPROM writes, no measuring, no switching\r\n"
	    "uptime\r\n"
	    "heap             free FreeRTOS heap\r\n"
	    "tasks            tasks, state, stack left\r\n");
	console_puts("beep [hz] [ms]   default 2900 Hz, 200 ms\r\n"
	    "reboot\r\n"
	    "update           into the bootloader (tools/ble-update.py)\r\n");
#if HWSCAN
	console_puts("i2cscan [scl sda] I2C devices, default PB6/7, PB8/9, PB10/11\r\n"
	    "pin <Pxn> [0|1|in|up|down] drive/release a free pin, read it\r\n");
#endif
	console_puts("poweroff         release the power hold\r\n"
	    "eeprom           dump the I2C EEPROM (tools/eeprom-save.py)\r\n"
	    "eeprom get <n>   one setting\r\n"
	    "watch [s] <command>  run it again every s seconds (2), in place; Enter stops\r\n");
	return;
#endif
	console_puts("status           overview: cells, MOSFETs, temperatures, balancer\r\n"
	    "uptime\r\n"
	    "heap             free FreeRTOS heap\r\n"
	    "tasks            tasks, state, stack left\r\n");
	console_puts("beep [hz] [ms]   default 2900 Hz, 200 ms\r\n"
	    "reboot\r\n"
	    "update           into the bootloader (tools/ble-update.py)\r\n");
	console_puts("sr               74HC595 state\r\n"
	    "sr off           all 0 except keep bits\r\n"
	    "sr one <0..23>   only that output on (+ keep bits)\r\n"
	    "sr keep <hex>    bits always on, e.g. Bluetooth power\r\n");
	console_puts("sr set <hex>     any pattern (+ keep bits): careful\r\n"
	    "sr oe <0|1>      output enable, 0 = power off\r\n");
	console_puts("adc              all ADC pins, mV\r\n");
#if HWSCAN
	console_puts("scan [ms]        ADC with each 595 output on alone\r\n"
	    "scan pairs [ms]  also every two outputs: NO battery\r\n"
	    "scan gpio [ms]   each free MCU pin driven, with each output\r\n"
	    "i2cscan [scl sda] I2C devices, default PB6/7, PB8/9, PB10/11\r\n"
	    "pin <Pxn> [0|1|in|up|down] drive/release a free pin, read it\r\n");
#endif
	console_puts("poweroff         release the power hold\r\n"
	    "aux              aux chip receiver (PB2): counters, last frame, temps\r\n"
	    "cells [delay_ms] measure the 8 cells (original sequence)\r\n"
	    "eeprom           dump the I2C EEPROM\r\n"
	    "eeprom get <n>   one setting (README: docs/settings.md)\r\n"
	    "eeprom set <n> <value>  write a setting, no range check\r\n"
	    "eeprom write <addr> <hex>  raw bytes (hex address, up to 16)\r\n"
	    "cal [mV|current mA|factor charge|discharge f|reset]  voltage / current calibration, saved\r\n"
	    "mos [off | chg|dsg|pre|heat on|off]  MOSFETs, status\r\n"
	    "mos pulse <us> [count] [gap_us]  discharge on for us (scope test; prot auto off)\r\n"
	    "prot [auto on|off]  protection: faults, limits, auto switching\r\n"
	    "prot limit <upper %> <lower %> | off  charge switch off at upper SOC, on at lower\r\n"
	    "charge on|off    the charge switch, as in the app (saved)\r\n"
	    "discharge on|off the discharge switch, as in the app (saved)\r\n"
	    "prot measure on|off  debug: stop cell and current readings (MOSFETs off)\r\n"
	    "soc              SOC, learned capacity, own consumption\r\n"
	    "syslog           the app's system log, newest first\r\n"
	    "soc self <mW> <mW powersave>  board's own consumption\r\n"
	    "soc capacity reset  full capacity back to nominal\r\n"
	    "bal [status]     balancer state\r\n"
	    "bal start [s] [cells]  balance in the background (0: until stopped)\r\n"
	    "bal stop\r\n"
	    "bal draw|push <cell> [ms] [limit] [hold]  one burst, traced\r\n"
	    "wire [scan]          wire resistance: last scan, settings; scan again\r\n"
	    "watch [s] <command>  run it again every s seconds (2), in place; Enter stops\r\n");
}


/* watch [s] <command ...>: the rest of the line, joined again */
static void cmd_watch(int argc, char **argv)
{
	int first = 1;
	uint32_t ms = 2000;
	// Seconds, one decimal at most: "5", "0.5", "1.5"
	if (argc > 1) {
		const char *p = argv[1];
		uint32_t v = 0;
		int digits = 0, tenths = -1;
		for (; *p >= '0' && *p <= '9' && v < 100000; ++p, ++digits)
			v = v * 10 + (*p - '0');
		if (*p == '.' && p[1] >= '0' && p[1] <= '9') {
			tenths = p[1] - '0';
			p += 2;
		}
		if (!*p && (digits || tenths >= 0)) {
			ms = v * 1000 + (tenths > 0 ? tenths * 100 : 0);
			first = 2;
		}
	}
	if (first >= argc || ms < WATCH_MIN_MS || ms > WATCH_MAX_MS || !strcmp(argv[first], "watch")) {
		out("watch [s] <command>   s 0.5..3600, default 2; any input stops it\r\n");
		return;
	}
	size_t len = 0;
	for (int k = first; k < argc; ++k) {
		size_t n = strlen(argv[k]);
		if (len + n + 2 > sizeof watch_cmd) {
			out("refused: command too long\r\n");
			return;
		}
		if (len)
			watch_cmd[len++] = ' ';
		memcpy(watch_cmd + len, argv[k], n);
		len += n;
	}
	watch_cmd[len] = 0;
	watch_ms = ms;
	watch_next = xTaskGetTickCount();	// the first one at once
	static const char clear[] = "\x1b[H\x1b[2J";	// once, at the start
	ble_uart_write((const uint8_t *)clear, sizeof clear - 1);
}


void console_watch_stop()
{
	if (!watch_ms)
		return;
	watch_ms = 0;
	out("\r\n-- watch stopped\r\n");
}


uint32_t console_watch_wait()
{
	if (!watch_ms)
		return portMAX_DELAY;
	int32_t left = (int32_t)(watch_next - xTaskGetTickCount());
	return left > 0 ? (uint32_t)left : 0;
}


void console_watch_run()
{
	if (!watch_ms || console_watch_wait())
		return;
	watch_next = xTaskGetTickCount() + pdMS_TO_TICKS(watch_ms);
	char line[CMD_MAX];
	memcpy(line, watch_cmd, sizeof line);
	// Home, then over the last run line by line, the rest below cleared
	static const char home[] = "\x1b[H", rest[] = "\x1b[J";
	ble_uart_write((const uint8_t *)home, sizeof home - 1);
	redraw = true;
	out("every %lu.%lu s: %s   (Enter stops)\r\n", (unsigned long)(watch_ms / 1000),
		(unsigned long)(watch_ms % 1000 / 100), watch_cmd);
	execute(line);
	redraw = false;
	ble_uart_write((const uint8_t *)rest, sizeof rest - 1);
}


static void cmd_log(int, char **)
{
	log_dump();
	log_set_live(true);
}


static void cmd_quiet(int, char **)
{
	log_set_live(false);
	out("live log off\r\n");
}


static void cmd_uptime(int, char **)
{
	TickType_t t = xTaskGetTickCount() / configTICK_RATE_HZ;
	out("%lu d %02lu:%02lu:%02lu\r\n", (unsigned long)(t / 86400), (unsigned long)(t / 3600 % 24),
		(unsigned long)(t / 60 % 60), (unsigned long)(t % 60));
}


static void cmd_heap(int, char **)
{
	out("free %u, lowest %u of %u bytes\r\n", (unsigned)xPortGetFreeHeapSize(),
		(unsigned)xPortGetMinimumEverFreeHeapSize(), (unsigned)configTOTAL_HEAP_SIZE);
}


static void cmd_tasks(int, char **)
{
	static_assert(sizeof(TaskStatus_t) * MAX_TASKS <= CONSOLE_SCRATCH);
	TaskStatus_t *tasks = (TaskStatus_t *)console_scratch;
	static const char states[] = "XRBSD";	// running, ready, blocked, suspended, deleted

	UBaseType_t n = uxTaskGetSystemState(tasks, MAX_TASKS, nullptr);
	out("name         state prio stack left (words)\r\n");
	for( UBaseType_t i = 0; i < n; ++i ) {
		TaskStatus_t &t = tasks[i];
		out("%-12s %c     %2lu   %u\r\n", t.pcTaskName,
			t.eCurrentState < 5 ? states[t.eCurrentState] : '?',
			(unsigned long)t.uxCurrentPriority, (unsigned)t.usStackHighWaterMark);
	}
}


static void cmd_beep(int argc, char **argv)
{
	uint32_t hz = argc > 1 ? strtoul(argv[1], nullptr, 0) : BUZZER_DEFAULT_HZ;
	uint32_t ms = argc > 2 ? strtoul(argv[2], nullptr, 0) : 200;
	if( ms > 5000 )
		ms = 5000;
	buzzer_beep(ms, hz);
	out("ok\r\n");
}


static void cmd_poweroff(int, char **)
{
	out("power off, unless the button is held\r\n");
#if READONLY
	// Nothing else runs: only the power hold to release
	log_printf("power off");
	buzzer_beep(100, 1000);
	vTaskDelay(pdMS_TO_TICKS(150));
	shiftreg_enable(false);
	return;
#endif
	vTaskDelay(pdMS_TO_TICKS(100));
	// Commands run under hw_lock(), power_off() takes it itself (not
	// recursive: it hung there, the power on)
	hw_unlock();
	power_off(ev::POWEROFF_CMD);
	hw_lock();
}


static void cmd_update(int, char **)
{
	out("into the bootloader: run tools/ble-update.py\r\n");
	update_enter();
}


static void cmd_reboot(int, char **)
{
	out("rebooting\r\n");
	vTaskDelay(pdMS_TO_TICKS(100));
	boot_count_clear();
	scb_reset_system();
}


#if !READONLY
static void sr_show()
{
	uint32_t v = shiftreg_value();
	out("sr %06lx, outputs %s, keep %06lx\r\n", (unsigned long)v,
		shiftreg_enabled() ? "enabled" : "disabled", (unsigned long)shiftreg_keep());
	for( int chip = 0; chip < SHIFTREG_BITS / 8; ++chip ) {
		out("  chip %d Q7..Q0:", chip);
		for( int q = 7; q >= 0; --q )
			out(" %lu", (unsigned long)(v >> (chip * 8 + q)) & 1);
		out("\r\n");
	}
}


static void cmd_sr(int argc, char **argv)
{
	if( argc < 2 ) {
		sr_show();
		return;
	}

	if( !strcmp(argv[1], "off") ) {
		shiftreg_write(0);
		log_printf("sr: all 0 except keep bits");
	} else if( !strcmp(argv[1], "one") && argc > 2 ) {
		unsigned long n = strtoul(argv[2], nullptr, 0);
		if( n >= SHIFTREG_BITS ) {
			out("output 0..%d\r\n", SHIFTREG_BITS - 1);
			return;
		}
		// The latch switches all outputs at once, no two old+new on together
		shiftreg_write(1u << n);
		log_printf("sr: output %lu (chip %lu Q%lu) on, plus keep %06lx", n, n / 8, n % 8,
			(unsigned long)shiftreg_keep());
	} else if( !strcmp(argv[1], "set") && argc > 2 ) {
		uint32_t v = strtoul(argv[2], nullptr, 16);
		shiftreg_write(v);
		log_printf("sr: set %06lx", (unsigned long)shiftreg_value());
	} else if( !strcmp(argv[1], "keep") && argc > 2 ) {
		shiftreg_set_keep(strtoul(argv[2], nullptr, 16));
		log_printf("sr: keep %06lx", (unsigned long)shiftreg_keep());
	} else if( !strcmp(argv[1], "oe") && argc > 2 ) {
		shiftreg_enable(strtoul(argv[2], nullptr, 0) != 0);
		log_printf("sr: outputs %s", shiftreg_enabled() ? "enabled" : "disabled");
	} else {
		out("try help\r\n");
		return;
	}
	sr_show();
}


static void cmd_adc(int, char **)
{
	uint32_t mv[ADC_PINS];
	adc_read_all_mv(mv);
	out("VDDA %lu mV, DMA timeouts %lu\r\n", (unsigned long)adc_vdda_mv(),
		(unsigned long)adc_dma_timeouts());
	for( int i = 0; i < ADC_PINS; ++i )
		out("%s %5lu mV\r\n", adc_pins[i].name, (unsigned long)mv[i]);
}
#endif


#if HWSCAN && !READONLY
static void cmd_scan(int argc, char **argv)
{
	bool pairs = argc > 1 && !strcmp(argv[1], "pairs");
	bool gpio = argc > 1 && !strcmp(argv[1], "gpio");
	int arg = pairs || gpio ? 2 : 1;
	uint32_t settle_ms = argc > arg ? strtoul(argv[arg], nullptr, 0) : 50;
	if( settle_ms < 1 || settle_ms > 2000 ) {
		out("settle 1..2000 ms\r\n");
		return;
	}
	if( gpio )
		scan_gpio(settle_ms);
	else
		scan_run(pairs, settle_ms);
}
#endif


struct Command
{
	const char *name;
	void (*run)(int argc, char **argv);
};

#if READONLY
/* Read-only build: only what touches nothing but the console, the
 * EEPROM (read), the buzzer and the power hold. pin (HWSCAN) drives a
 * pin: only on request */
static const Command commands[] = {
	{ "help", cmd_help },
	{ "log", cmd_log },
	{ "quiet", cmd_quiet },
	{ "uptime", cmd_uptime },
	{ "heap", cmd_heap },
	{ "tasks", cmd_tasks },
	{ "beep", cmd_beep },
	{ "reboot", cmd_reboot },
	{ "update", cmd_update },
#if HWSCAN
	{ "i2cscan", i2cscan_command },
	{ "pin", pin_command },
#endif
	{ "poweroff", cmd_poweroff },
	{ "eeprom", eeprom_command },
	{ "watch", cmd_watch },
};
#else
static const Command commands[] = {
	{ "help", cmd_help },
	{ "log", cmd_log },
	{ "quiet", cmd_quiet },
	{ "status", status_command },
	{ "uptime", cmd_uptime },
	{ "heap", cmd_heap },
	{ "tasks", cmd_tasks },
	{ "beep", cmd_beep },
	{ "reboot", cmd_reboot },
	{ "update", cmd_update },
	{ "sr", cmd_sr },
	{ "adc", cmd_adc },
#if HWSCAN
	{ "scan", cmd_scan },
	{ "i2cscan", i2cscan_command },
	{ "pin", pin_command },
#endif
	{ "poweroff", cmd_poweroff },
	{ "aux", aux_command },
	{ "cells", cells_command },
	{ "eeprom", eeprom_command },
	{ "mos", mos_command },
	{ "cal", cal_command },
	{ "bal", balance_command },
	{ "wire", wire_command },
	{ "prot", protect_command },
	{ "charge", protect_switch_command },
	{ "discharge", protect_switch_command },
	{ "soc", soc_command },
	{ "syslog", syslog_command },
	{ "watch", cmd_watch },
};
#endif


static void execute(char *line)
{
	// Split on spaces in place (newlib's strtok mallocs its state)
	char *argv[8];
	int argc = 0;
	for( char *p = line; *p && argc < 8; ) {
		while( *p == ' ' || *p == '\t' )
			*p++ = 0;
		if( !*p )
			break;
		argv[argc++] = p;
		while( *p && *p != ' ' && *p != '\t' )
			++p;
	}
	if( !argc )
		return;

	// Someone typed into the console: it's attached, logs go there too
	log_set_live(true);

	for( const Command &c : commands ) {
		if( !strcmp(argv[0], c.name) ) {
			// Not in the middle of a balancer slice
			hw_lock();
			c.run(argc, argv);
			hw_unlock();
			return;
		}
	}
	out("unknown command '%s', try help\r\n", argv[0]);
}


void console_reset()
{
	cmd_len = 0;
	watch_ms = 0;
}


int console_drop_line()
{
	int n = (int)cmd_len;
	cmd_len = 0;
	return n;
}


void console_feed(char c)
{
	// \r\n is one line end: the \n mustn't stop a watch the \r started
	static bool after_cr;
	bool pair = after_cr && c == '\n';
	after_cr = c == '\r';
	if (pair)
		return;
	// Any other input ends a watch; the line itself still runs
	console_watch_stop();
	if( c == '\r' || c == '\n' ) {
		cmd[cmd_len] = 0;
		cmd_len = 0;
		execute(cmd);
		return;
	}

	// Only printable text, anything else (binary noise) is dropped
	if( c >= ' ' && c < 0x7f && cmd_len < CMD_MAX - 1 )
		cmd[cmd_len++] = c;
}


/* printf() from printf/printf.c ends up here: straight to the console */
extern "C" int _write(int, const char *data, int len)
{
	write_text(data, len);
	return len;
}
