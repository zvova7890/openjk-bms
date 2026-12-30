#ifndef CELLS_H
#define CELLS_H

#include <stdint.h>
/*
 * Cell voltage measurement, as the original firmware does it (BD6A24S8P
 * task_SampleBalance, sample_cells):
 *
 * - PA11 high enables the measurement circuit
 * - 595 bits (shiftreg numbering): 11 + n = balance tap n (cell n between
 *   taps n and n+1), 6/7 = polarity for odd/even cells, 9 = precheck mode
 *   (read on PA4, about cell / 21 around VDDA / 2), 10 = measure mode
 *   (read on PA5, cell / 1.68 (board.h BOARD_CELL_DIVIDER), scaled with the calibrated vref, calib.h)
 * - per cell: polarity only, 1 ms, + taps, precheck, measure mode, 1 ms,
 *   ADC, then taps off and polarity off again
 *
 * Console: cells [delay_ms]   delay between measure mode and the ADC read
 */
void cells_command(int argc, char **argv);

/* BOARD_CELLS (how many cells the board can measure and balance) and the
 * tap bits: the model's board.h. The pack's own count is setting 27
 * (setting::CELL_COUNT), up to BOARD_CELLS; arrays are sized by the board,
 * loops run over the pack's count */
#include "board.h"

static_assert(BOARD_CELLS >= 2 && BOARD_CELLS <= 32,
	"BOARD_CELLS: 2..32 (the app's frames have 32 cells, balance_pick.h bit masks)");

/* Cell taps, shift register and the measurement circuit: one user at a
 * time. Console commands run under it (console.cpp), the balancer task
 * takes it for each slice */
void hw_lock();
void hw_unlock();

/* PA11: measurement circuit enable. It draws ~9 mA from the pack while on
 * (20 V lab supply: 30 mA board current against 21 mA), so it's on only
 * while something reads: cells_begin() before, cells_end() after */
void cells_enable(bool on);
bool cells_enabled();
/* On, 10 ms to settle, unless on already; false: it was off */
bool cells_begin();
/* Off again, if cells_begin() switched it on (was: what it returned) */
void cells_end(bool was);
/* Polarity and tap bits of cell n (0 based) */
uint32_t cell_bits(int n);
/* As the original: polarity (+ extra bits), 1 ms, + taps */
void cell_select(int n, uint32_t extra = 0);
/* Taps off, 1 ms, polarity off, 1 ms */
void cell_deselect(int n);
/* One cell in mV, measurement enabled. Wire resistance compensated, as
 * the original: minus pack current * the cell's wire resistance setting */
uint32_t cell_read_mv(int n);
/* Without the compensation */
uint32_t cell_read_raw_mv(int n);
/* The cell selected now (polarity, taps, SR_MEASURE set by the caller) */
uint32_t cell_read_selected_mv();
/* Wire resistance of cell n for the compensation, uOhm (settings 34..) */
void cells_set_wire_uohm(int n, uint32_t uohm);
/* A round of all the cells (cell_read_mv), handed on: the protection's
 * pass between two balancer slices serves the next slice too, not a second
 * round right after it. All three under hw_lock(). Take: once, no older than
 * CELLS_ROUND_MS and with at least n cells; false: read them yourself.
 * Drop: the cells are about to be loaded */
#define CELLS_ROUND_MS 100
void cells_round_put(const uint32_t *mv, int n);
bool cells_round_take(uint32_t *mv, int n);
void cells_round_drop();
/* 42 samples sorted, mean of the middle third, raw */
uint32_t cells_adc_filtered(uint8_t channel);

#endif
