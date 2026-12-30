#ifndef CONSOLE_H
#define CONSOLE_H

#include <stdint.h>

/*
 * Text console over Bluetooth, next to the JK protocol on the same link
 * (tools/ble-console). Lines end with \r or \n. Any command attaches the
 * console (live log on); a JK app command detaches it again.
 */

void console_feed(char c);
/* Forgets a half typed line (link reset) */
void console_reset();
/* Forgets an unfinished line only (input that stopped short); returns how
 * many characters it held */
int console_drop_line();

/* watch: ticks until the next run (portMAX_DELAY: none), the run when
 * due, and stopping it (any console input does too). BLE task */
uint32_t console_watch_wait();
void console_watch_run();
void console_watch_stop();

/* Straight to the Bluetooth console (not the log) */
void console_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* As is, any length (console_printf cuts at 191 bytes) */
void console_puts(const char *s);

/* One buffer for the commands that need a big one while they run (tasks,
 * eeprom's dump, bal draw / push's trace). Commands run one at a time, in
 * the Bluetooth task: nothing in it outlives the command, and no other
 * task may touch it */
#define CONSOLE_SCRATCH 432
extern uint32_t console_scratch[CONSOLE_SCRATCH / 4];

#endif
