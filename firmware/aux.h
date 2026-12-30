#ifndef AUX_H
#define AUX_H

#include <stdint.h>
/*
 * Auxiliary chip (temperatures): soft UART receive on PB2, as the original
 * firmware (2400 8N1, input with pull-up). One frame a second: 55 AA ...,
 * 32 bytes, byte 30 = 0x03, byte 31 = sum of bytes 0..30. NTC resistances
 * in ohms, i32 at 8/12/16/20 (T1..T4) and 24 (MOS).
 *
 * Pack current comes from the same frame (BD6A V19.04 FUN_08014524 /
 * FUN_08014248): u16 at 2 = charge raw, u16 at 4 = discharge raw, the
 * larger one counts (the original: under 2 = 0; here: from 1). BD6A: charge mA = raw * k * 40 / 10000,
 * discharge mA = -raw * k * 80 / 10000, k = calibration (10000 = 1.0, a
 * low and a high range factor at EEPROM 0x250, which this board's V15
 * block doesn't match). This board: aux_counts_ma() both ways, times k
 * from calib.h.
 * i16 at 6 and byte 28: unknown (BD6A copies them while current flows).
 *
 * Received in the background: EXTI2 on the start bit's falling edge, then
 * TIM4 samples the middle of each bit (both above
 * configMAX_SYSCALL_INTERRUPT_PRIORITY: no FreeRTOS calls, critical
 * sections don't delay them). The "aux" task assembles frames from the
 * byte ring and keeps the latest temperatures.
 *
 * Console: aux             receiver counters and the last frame, decoded
 *          aux watch on|off log each change of the current counts (for
 *                           measuring the count steps with a meter)
 */
void aux_command(int argc, char **argv);

/* Raw counts to mA, both ways, before calibration (calib.h): the middle
 * of the currents that give each count, 77.5 mA a count + 131 (meter and
 * aux watch, 0.30..1.15 A: every step 2|3 .. 12|13 within 25 mA of the
 * line; 24 counts at 2.0 A). Count 1 off the line: it starts at ~153 mA
 * (151 flickers 0 / 1, 155 holds 1), its step ~94 mA wide up to ~247, so
 * AUX_MA_ONE_COUNT. 0: no current (holds at 0 with none). The original
 * drops 1 count as 0 */
#define AUX_MA_PER_COUNT 77	/* rounded, for limits */
#define AUX_MA_ONE_COUNT 200
uint32_t aux_counts_ma(uint32_t raw);

/* No frame for this long: the aux values are gone (no current, no
 * temperatures: protect.cpp blocks both switches) */
#define AUX_TIMEOUT_MS 3000

#define AUX_NTC 5
#define AUX_NTC_MOS 4	/* index of the MOSFET sensor */

/* Battery sensors fitted: T1..T<n> (the original reports 2, BD6A V19.04
 * RS485 field 0x86, and has no setting for it). Others aren't shown */
#define BATTERY_NTC 2

/* Starts the receiver and the task */
void aux_init();
/* Debug ("prot measure"): stop / start taking the aux chip's frames. The
 * chip itself runs on, only the receiver (EXTI2, TIM4) stops; readers see
 * no frame after 3 s */
void aux_receive(bool on);

/* Latest temperatures, tenths of a degree C (B 3950, 10k at 25 C, as the
 * original); AUX_NO_SENSOR where none is fitted. false when no good frame
 * came in the last 3 s. seq: the frame's number (counts good frames), to
 * tell a new frame from the same one read again */
#define AUX_NO_SENSOR (-2000)
bool aux_temps(int16_t decidegrees[AUX_NTC], uint32_t *seq = nullptr);

/* Latest pack current, mA, charge positive; raw values from the frame.
 * false when no good frame came in the last 3 s */
struct AuxCurrent
{
	int32_t ma;
	uint16_t charge_raw, discharge_raw;
	int16_t word6;
	uint8_t byte28;
};
bool aux_current(AuxCurrent &c);

/* The current's temperature drift, compensated by the MOS sensor's reading
 * in the same frame: ppm per kelvin, and the temperature it reads right
 * at, 0.1 C. From the board (BOARD_CURRENT_TEMPCO_*); the console's
 * "cal tempco" changes them until a reboot */
void aux_tempco(int32_t &ppm, int16_t &ref_dc);
void aux_tempco_set(int32_t ppm, int16_t ref_dc);

#endif
