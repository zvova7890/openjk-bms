#ifndef LOG_H
#define LOG_H

/*
 * Log lines with an uptime stamp. Kept in a RAM ring buffer, and while a
 * console is attached (see console.h) also sent over Bluetooth.
 * Task context or before the scheduler starts, not from ISRs.
 */

void log_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Sends the ring buffer over Bluetooth, oldest first */
void log_dump();

void log_set_live(bool on);
bool log_live();

#endif
