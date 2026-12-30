#ifndef BALANCE_PICK_H
#define BALANCE_PICK_H

/*
 * Which cells the balancer works on (balance.cpp), apart from the hardware
 * so it's tested on the PC (test/test_balance_pick.cpp).
 *
 * Measured on this board, balancer idle: a cell reads +-1.1 mV (sd), so one
 * round of 8 equal cells spreads 3-4 mV by noise alone, and the highest of
 * equal cells is a different one every time. Picking on single readings
 * drew from every cell in turn and pushed into cells just drawn from. So:
 *
 * - each cell is averaged over its last SAMPLES readings (one a slice):
 *   about 0.4 mV of noise left; 8 equal cells then spread ~1.1 mV
 * - sticky: the draw source stays until another cell averages MARGIN_MV
 *   over it
 * - a draw takes turns over a group: before its first slice, the source
 *   (lead) and every cell within BOARD_CELL_NOISE_MV of it, in the upper
 *   half of the spread, not pushed into since full. Each slice draws from
 *   the next of them, a little from all the highest instead of draining
 *   one until it reads low; the lead first, or the last cycle's next cell
 *   if it's still in (a piece can end part way round). The group stays until the
 *   capacitor is empty. At 1.5 A (100 A board) a drawn cell sags several mV at once:
 *   re-picked during a draw, it hopped over nearly every cell, the masks
 *   below then left one push target, the same cell every cycle
 * - a push takes turns too, the same way down: when the capacitor is full
 *   (before the phase's first push) the lowest cell and every cell within
 *   BOARD_CELL_NOISE_MV of it, in the lower half, not drawn from since
 *   empty; each slice pushes into the next. A cell that averages over
 *   the mean of all cells leaves the group (with one target, sticky by a
 *   margin, the same cell took every push while 8 cells were within the
 *   noise, and read high from its pushes). None left: the lowest
 * - no role flips: a cell drawn from since the capacitor was last empty
 *   isn't pushed into, one pushed into since it was last full isn't drawn
 *   from (a drawn cell reads low for a few seconds after)
 * - start at or over the trigger, stop under stop_mv(trigger): the trigger
 *   - HYST_MV, at least STOP_MIN_MV (the board's cell reading noise,
 *   BOARD_CELL_NOISE_MV, + 1: a spread within the noise is done; under it
 *   the spread never reliably drops), at most the trigger (a trigger near
 *   the noise has no gap: 4 starts at 4 and stops under 4)
 *
 * Units: averages in 1/8 mV ("x8").
 */

#include <stdint.h>

#include "cells.h"
#include "board.h"

/* Cell readings' noise, mV (board.h): balancing stops no lower, and the
 * piece adaptation judges no gap under it */
#ifndef BOARD_CELL_NOISE_MV
#define BOARD_CELL_NOISE_MV 3
#endif

namespace balpick
{

constexpr int SAMPLES = 8;
constexpr uint32_t MARGIN_MV = 2;
constexpr uint32_t HYST_MV = 2;
constexpr uint32_t STOP_MIN_MV = BOARD_CELL_NOISE_MV + 1;

struct State
{
	uint16_t ring[BOARD_CELLS][SAMPLES];
	int count;		// readings in the ring, up to SAMPLES
	int pos;
	int cells;
	int hi, lo;		// draw source now, push target; -1: none yet
	int lead;		// the group's highest when it formed; -1: none
	uint32_t group;		// bit n: drawn from in turn this cycle
	int plead;		// the push group's lowest when it formed; -1: none
	uint32_t pgroup;	// bit n: pushed into in turn this phase
	uint32_t drawn;		// bit n: drawn from since the capacitor was last empty
	uint32_t pushed;	// bit n: pushed into since it was last full
};

/* Everything from scratch, for cells cells */
void reset(State &s, int cells);
/* Only the readings (the picks and masks stay) */
void clear_samples(State &s);
/* One round of readings, mv[0..cells) */
void sample(State &s, const uint32_t mv[]);

/* Cell n's average, 1/8 mV; 0 with no reading */
uint32_t avg_x8(const State &s, int n);
/* Highest - lowest average of all cells, 1/8 mV */
uint32_t spread_x8(const State &s);
/* Highest and lowest average, mV (rounded) */
uint32_t max_mv(const State &s);
uint32_t min_mv(const State &s);

/* The draw source and push target from the averages: sticky, no flips */
void update(State &s);

/* The burst on cell n ran (DRAW: drew, PUSH: pushed into). drew() moves
 * the source to the group's next cell */
void drew(State &s, int n);
void pushed_into(State &s, int n);
/* The capacitor came full (end of a draw) / empty (end of a push) */
void full(State &s);
void empty(State &s);

/* A new start (balancing begins, or begins again after a stop): no masks,
 * no locked cells, both picked fresh from the averages. A draw cell locked
 * when the switch went off mid-draw was drawn from again without a look */
void restart(State &s);

/* Balancing stops under this (mV) */
uint32_t stop_mv(uint32_t trigger);

/*
 * Adaptive draw piece (balance.cpp): a draw ends at a full capacitor or
 * once it drew the piece, then the push to empty. After each such cycle
 * the two cells' averages are compared with theirs when the draw began:
 * - overshoot (the source now MARGIN_MV under the target, or under every
 *   other cell; the target MARGIN_MV over every other cell): halve
 * - else the draw stopped at a full capacitor: the piece is at most what
 *   it drew (it can't grow past a fill)
 * - else the gap between the two closed by under grow_pct: double
 * - else kept. Within min..max (max 0: up to a full capacitor)
 * A cycle whose two cells started under PIECE_MIN_GAP_MV apart isn't
 * judged at all (kept): the readings' noise (BOARD_CELL_NOISE_MV), and
 * the sticky picks often work on two nearly equal cells
 * Big cells at rest show little per piece: it grows to full fills; small
 * ones show it at once: it stays small and stops instead of stepping over.
 * mAs throughout
 */
struct PieceCfg
{
	uint32_t start, min, max;	// max 0: up to a full capacitor
	uint32_t grow_pct;
};
constexpr PieceCfg PIECE_DEFAULT = { 4000, 1000, 0, 25 };
constexpr uint32_t PIECE_CAP_MAS = 6553500;	// max 0: a full fill stops first

constexpr uint32_t PIECE_MIN_GAP_MV = BOARD_CELL_NOISE_MV;

enum PieceWhy : uint8_t { PIECE_START, PIECE_KEPT, PIECE_DOUBLED, PIECE_HALVED, PIECE_AT_FULL, PIECE_SMALL_GAP };

struct PieceStep
{
	uint32_t piece;
	PieceWhy why;
	int closed_pct;		// of the gap at the draw's start; negative: it widened
};

/* After a cycle: src drawn from, dst pushed into, start_x8 the averages
 * when the draw began, ended_full: the draw stopped at a full capacitor
 * after drawing drawn */
PieceStep adapt_piece(uint32_t piece, const PieceCfg &c, const uint32_t start_x8[], const State &s,
	int src, int dst, bool ended_full, uint32_t drawn);

/* piece within c's limits */
uint32_t clamp_piece(uint32_t piece, const PieceCfg &c);

}

#endif
