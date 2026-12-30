/*
 * The balancer's choice of cells (balance_pick.h), with readings as this
 * board gave them balancer idle (8 cells): +-1.1 mV (sd) per reading, cells 1..7
 * equal, cell 8 5.5 mV low.
 */

#include "balance_pick.h"
#include "testlib.h"

namespace
{

/* The measured pack: 8 cells (on a board with at least that many taps) */
constexpr int N = 8;
static_assert(BOARD_CELLS >= N, "the tests describe an 8 cell pack");

uint32_t rng = 12345;

/* -2..+2 mV, uniform: sd ~1.4 */
int noise()
{
	rng = rng * 1103515245u + 12345u;
	return (int)(rng >> 16) % 5 - 2;
}

/* One round: base[n] mV each, plus noise */
void round(balpick::State &s, const int base[])
{
	uint32_t mv[BOARD_CELLS] = {};
	for (int n = 0; n < N; ++n)
		mv[n] = (uint32_t)(base[n] + noise());
	balpick::sample(s, mv);
	balpick::update(s);
}

const int BOARD[BOARD_CELLS] = { 3650, 3650, 3650, 3650, 3650, 3650, 3650, 3644 };

}


TEST(one_round_spreads_over_the_trigger_by_noise_alone)
{
	// Why single readings don't do: 8 equal cells, 3 mV trigger
	int over = 0;
	const int equal[BOARD_CELLS] = { 3650, 3650, 3650, 3650, 3650, 3650, 3650, 3650 };
	for (int k = 0; k < 200; ++k) {
		balpick::State s;
		balpick::reset(s, N);
		round(s, equal);
		over += balpick::spread_x8(s) >= 3 * 8;
	}
	CHECK(over > 150);
}


TEST(averages_of_equal_cells_get_under_the_stop)
{
	const int equal[BOARD_CELLS] = { 3650, 3650, 3650, 3650, 3650, 3650, 3650, 3650 };
	balpick::State s;
	balpick::reset(s, N);
	int under = 0;
	for (int k = 0; k < 400; ++k) {
		round(s, equal);
		if (k >= balpick::SAMPLES)
			under += balpick::spread_x8(s) < balpick::stop_mv(3) * 8;
	}
	CHECK(under > 300);	// stop (under the noise floor) is reachable
}


TEST(the_low_cell_is_always_the_target)
{
	balpick::State s;
	balpick::reset(s, N);
	for (int k = 0; k < 400; ++k) {
		round(s, BOARD);
		if (k >= balpick::SAMPLES)
			CHECK_EQ(s.lo, 7);
	}
}


TEST(the_source_among_equal_cells_hardly_moves)
{
	balpick::State s;
	balpick::reset(s, N);
	int changes = 0, last = -1;
	for (int k = 0; k < 400; ++k) {
		round(s, BOARD);
		if (k >= balpick::SAMPLES && s.hi != last) {
			++changes;
			last = s.hi;
		}
	}
	CHECK(changes <= 3);	// single readings: a new one nearly every round
}


TEST(the_source_stays_until_another_is_2_mv_higher)
{
	int base[BOARD_CELLS] = { 3650, 3650, 3680, 3650, 3650, 3650, 3650, 3650 };
	balpick::State s;
	balpick::reset(s, N);
	for (int k = 0; k < 8; ++k) {
		uint32_t mv[BOARD_CELLS];
		for (int n = 0; n < BOARD_CELLS; ++n)
			mv[n] = (uint32_t)base[n];
		balpick::sample(s, mv);
	}
	balpick::update(s);
	CHECK_EQ(s.hi, 2);
	// Cell 3 comes down; cell 1 is 1 mV over it: stays on cell 3
	base[2] = 3650;
	base[0] = 3651;
	for (int k = 0; k < 8; ++k) {
		uint32_t mv[BOARD_CELLS];
		for (int n = 0; n < BOARD_CELLS; ++n)
			mv[n] = (uint32_t)base[n];
		balpick::sample(s, mv);
		balpick::update(s);
	}
	CHECK_EQ(s.hi, 2);
	// 3 mV over it: moves
	base[0] = 3653;
	for (int k = 0; k < 8; ++k) {
		uint32_t mv[BOARD_CELLS];
		for (int n = 0; n < BOARD_CELLS; ++n)
			mv[n] = (uint32_t)base[n];
		balpick::sample(s, mv);
		balpick::update(s);
	}
	CHECK_EQ(s.hi, 0);
}


TEST(no_push_into_a_cell_drawn_from_this_cycle)
{
	int base[BOARD_CELLS] = { 3650, 3640, 3650, 3650, 3650, 3650, 3650, 3646 };
	balpick::State s;
	balpick::reset(s, N);
	uint32_t mv[BOARD_CELLS];
	for (int n = 0; n < BOARD_CELLS; ++n)
		mv[n] = (uint32_t)base[n];
	for (int k = 0; k < 8; ++k)
		balpick::sample(s, mv);
	balpick::drew(s, 1);	// cell 2 drawn from: it reads low now
	balpick::update(s);
	CHECK_EQ(s.lo, 7);	// the next lowest instead
	balpick::empty(s);	// a new cycle
	s.lo = -1;
	balpick::update(s);
	CHECK_EQ(s.lo, 1);
}


TEST(no_draw_from_a_cell_pushed_into_this_cycle)
{
	int base[BOARD_CELLS] = { 3650, 3650, 3650, 3650, 3660, 3655, 3650, 3650 };
	balpick::State s;
	balpick::reset(s, N);
	uint32_t mv[BOARD_CELLS];
	for (int n = 0; n < BOARD_CELLS; ++n)
		mv[n] = (uint32_t)base[n];
	for (int k = 0; k < 8; ++k)
		balpick::sample(s, mv);
	balpick::pushed_into(s, 4);	// cell 5 pushed into: reads high now
	balpick::update(s);
	CHECK_EQ(s.hi, 5);
	balpick::full(s);
	s.hi = -1;
	balpick::update(s);
	CHECK_EQ(s.hi, 4);
}


/* One balancing cycle as balance.cpp runs it: a draw slice by slice until
 * the capacitor is full, then a push until it's empty. The cell drawn from
 * reads sag mV low, the one pushed into rise mV high (1.5 A on the 100 A
 * board: several mV at once) */
void cycle(balpick::State &s, int base[], int slices, int sag, int &drawn_from, int &pushed_into)
{
	drawn_from = pushed_into = -1;
	uint32_t group = 0;
	for (int k = 0; k < slices; ++k) {
		int now[BOARD_CELLS];
		for (int n = 0; n < BOARD_CELLS; ++n)
			now[n] = base[n] - (n == s.hi && k ? sag : 0);
		round(s, now);
		if (!k) {
			group = s.group;
			drawn_from = s.lead;
		}
		CHECK_EQ(s.group, group);	// the group stays the whole draw
		CHECK(s.group >> s.hi & 1);	// and each slice draws from it
		balpick::drew(s, s.hi);
	}
	balpick::full(s);
	uint32_t pgroup = 0;
	for (int k = 0; k < slices / 3; ++k) {
		int now[BOARD_CELLS];
		for (int n = 0; n < BOARD_CELLS; ++n)
			now[n] = base[n] + (n == s.lo && k ? sag : 0);
		round(s, now);
		if (!k) {
			pgroup = s.pgroup;
			pushed_into = s.plead;
		}
		CHECK(!(s.pgroup & ~pgroup));	// the push group only shrinks
		CHECK(!(s.group >> s.lo & 1));	// never one of the draw group
		balpick::pushed_into(s, s.lo);
	}
	balpick::empty(s);
}


TEST(a_sagging_source_is_kept_and_the_low_cell_gets_the_push)
{
	// The 100 A board's log: cells 1 and 4 lowest, 8 highest; the
	// balancer pushed into cell 7 every cycle
	int base[BOARD_CELLS] = { 3631, 3633, 3633, 3630, 3636, 3633, 3637, 3640 };
	balpick::State s;
	balpick::reset(s, N);
	for (int k = 0; k < balpick::SAMPLES; ++k)
		round(s, base);
	for (int c = 0; c < 4; ++c) {
		int from, into;
		cycle(s, base, 45, 8, from, into);
		CHECK(from == 7 || from == 6 || from == 4);	// a high cell
		CHECK(into == 0 || into == 3);			// a low cell
	}
}


TEST(equal_high_cells_are_drawn_in_turn)
{
	// Six cells equal, two 10 mV low: a little from each of the six in
	// turn, not one drained until it reads low
	int base[BOARD_CELLS] = { 3640, 3640, 3630, 3640, 3640, 3631, 3640, 3640 };
	balpick::State s;
	balpick::reset(s, N);
	for (int k = 0; k < balpick::SAMPLES; ++k)
		round(s, base);
	balpick::update(s);
	CHECK_EQ(s.group, 0xdbu);	// cells 1 2 4 5 7 8
	int count[BOARD_CELLS] = {};
	// Three pieces of 4 slices: the turns go on across cycles
	for (int c = 0; c < 3; ++c) {
		for (int k = 0; k < 4; ++k) {
			int now[BOARD_CELLS];
			for (int n = 0; n < N; ++n)
				now[n] = base[n] - (n == s.hi ? 3 : 0);	// the drawn cell sags
			round(s, now);
			CHECK(s.group >> s.hi & 1);
			++count[s.hi];
			balpick::drew(s, s.hi);
		}
		balpick::full(s);
		round(s, base);
		CHECK(s.lo == 2 || s.lo == 5);	// a low cell
		balpick::pushed_into(s, s.lo);
		balpick::empty(s);
	}
	for (int n = 0; n < N; ++n)
		CHECK_EQ(count[n], (0xdb >> n & 1) ? 2 : 0);	// 12 slices, 2 each
}


TEST(one_clearly_highest_cell_is_drawn_alone)
{
	// Cell 3 10 mV over six equal cells, cell 8 low: every slice from cell
	// 3, no turns over the others
	int base[BOARD_CELLS] = { 3600, 3600, 3610, 3600, 3600, 3600, 3600, 3590 };
	balpick::State s;
	balpick::reset(s, N);
	for (int k = 0; k < balpick::SAMPLES; ++k)
		round(s, base);
	for (int k = 0; k < 8; ++k) {
		round(s, base);
		CHECK_EQ(s.group, 1u << 2);
		CHECK_EQ(s.hi, 2);
		balpick::drew(s, s.hi);
	}
	balpick::full(s);
	round(s, base);
	CHECK_EQ(s.lo, 7);
}


TEST(a_former_push_target_now_highest_is_drawn_not_pushed_into)
{
	// The board: cell 8 was the low cell, pushed into every cycle; then it
	// read 30 mV over the rest while balancing went on. It was kept out of
	// the draws (pushed into last cycle), the group took every other cell,
	// and the only push target left was cell 8 itself, every cycle
	int low8[BOARD_CELLS] = { 3600, 3600, 3600, 3600, 3600, 3600, 3600, 3580 };
	balpick::State s;
	balpick::reset(s, N);
	for (int k = 0; k < balpick::SAMPLES; ++k)
		round(s, low8);
	int from, into;
	cycle(s, low8, 12, 0, from, into);
	CHECK_EQ(into, 7);
	int high8[BOARD_CELLS] = { 3600, 3600, 3600, 3600, 3600, 3600, 3600, 3630 };
	for (int k = 0; k < balpick::SAMPLES; ++k)
		round(s, high8);
	for (int c = 0; c < 3; ++c) {
		cycle(s, high8, 12, 0, from, into);
		CHECK(into != 7);			// never into the highest
		if (c)
			CHECK_EQ(from, 7);		// drawn from from the next cycle on
	}
	CHECK_EQ(s.group, 0u);		// after empty
	balpick::update(s);
	CHECK_EQ(s.group, 1u << 7);	// alone: 30 mV over the rest
}


TEST(the_group_is_the_upper_half_within_the_noise)
{
	// Exact readings (no noise): 5 mV under the top is out, 2 is in; the
	// lowest is never in, even with a spread under twice the noise
	auto group_of = [](const uint32_t mv[]) {
		balpick::State s;
		balpick::reset(s, N);
		for (int k = 0; k < balpick::SAMPLES; ++k)
			balpick::sample(s, mv);
		balpick::update(s);
		return s.group;
	};
	const uint32_t a[BOARD_CELLS] = { 3640, 3639, 3635, 3638, 3620, 3620, 3620, 3620 };
	CHECK_EQ(group_of(a), 0x0bu);	// cells 1 2 4
	const uint32_t b[BOARD_CELLS] = { 3624, 3623, 3622, 3622, 3622, 3622, 3622, 3621 };
	CHECK_EQ(group_of(b), 0x03u);	// over the middle (3622.5): cells 1 2, not 8
}


TEST(a_restart_picks_fresh_though_a_draw_cell_was_locked)
{
	// The switch went off mid-draw on cell 2; meanwhile it became the lowest
	int base[BOARD_CELLS] = { 3622, 3650, 3628, 3627, 3628, 3628, 3627, 3625 };
	balpick::State s;
	balpick::reset(s, N);
	for (int k = 0; k < balpick::SAMPLES; ++k)
		round(s, base);
	CHECK_EQ(s.hi, 1);
	balpick::drew(s, 1);			// locked on cell 2
	base[1] = 3608;				// drained: now the lowest
	for (int k = 0; k < balpick::SAMPLES; ++k)
		round(s, base);
	CHECK_EQ(s.hi, 1);			// still locked (the mask stays)
	balpick::restart(s);			// switched on again
	CHECK(s.hi != 1);
	CHECK(base[s.hi] >= 3627);		// one of the highest
	CHECK_EQ(s.lo, 1);			// cell 2 gets the push now
}


TEST(source_and_target_differ)
{
	balpick::State s;
	balpick::reset(s, 2);
	uint32_t mv[BOARD_CELLS] = { 3650, 3650 };
	for (int k = 0; k < 8; ++k) {
		balpick::sample(s, mv);
		balpick::update(s);
		CHECK(s.hi != s.lo);
	}
}


namespace
{

/* Averages of exactly mv (no noise), after a full ring */
void settle(balpick::State &s, const int mv[])
{
	uint32_t m[BOARD_CELLS] = {};
	for (int n = 0; n < N; ++n)
		m[n] = (uint32_t)mv[n];
	for (int k = 0; k < balpick::SAMPLES; ++k)
		balpick::sample(s, m);
}

/* One cycle from before to after: cell 7 drawn from, cell 0 pushed into */
balpick::PieceStep cycle_result(uint32_t piece, const int before[], const int after[], bool full = false,
	uint32_t drawn = 0)
{
	balpick::State s;
	balpick::reset(s, N);
	settle(s, before);
	uint32_t start[BOARD_CELLS];
	for (int n = 0; n < N; ++n)
		start[n] = balpick::avg_x8(s, n);
	settle(s, after);
	return balpick::adapt_piece(piece, balpick::PIECE_DEFAULT, start, s, 7, 0, full, drawn);
}

const int GAP10[BOARD_CELLS] = { 3640, 3645, 3645, 3645, 3645, 3645, 3645, 3650 };

}


TEST(piece_doubles_when_the_gap_hardly_moves)
{
	// A big cell at rest: 10 mV gap, closed by 1 mV
	int after[BOARD_CELLS] = { 3641, 3645, 3645, 3645, 3645, 3645, 3645, 3650 };
	balpick::PieceStep r = cycle_result(4000, GAP10, after);
	CHECK_EQ(r.why, balpick::PIECE_DOUBLED);
	CHECK_EQ(r.piece, 8000u);
	CHECK_EQ(r.closed_pct, 10);
}


TEST(piece_kept_when_the_gap_closes_enough)
{
	int after[BOARD_CELLS] = { 3642, 3645, 3645, 3645, 3645, 3645, 3645, 3647 };	// 5 of 10 mV
	balpick::PieceStep r = cycle_result(4000, GAP10, after);
	CHECK_EQ(r.why, balpick::PIECE_KEPT);
	CHECK_EQ(r.piece, 4000u);
	CHECK_EQ(r.closed_pct, 50);
}


TEST(piece_halves_on_an_overshoot)
{
	// A small cell: the source fell under the target
	int after[BOARD_CELLS] = { 3647, 3645, 3645, 3645, 3645, 3645, 3645, 3642 };
	balpick::PieceStep r = cycle_result(4000, GAP10, after);
	CHECK_EQ(r.why, balpick::PIECE_HALVED);
	CHECK_EQ(r.piece, 2000u);
	// The source clearly under the rest of the pack, the target not over it
	int after2[BOARD_CELLS] = { 3642, 3645, 3645, 3645, 3645, 3645, 3645, 3641 };
	CHECK_EQ(cycle_result(4000, GAP10, after2).why, balpick::PIECE_HALVED);
	// The target clearly over the rest
	int after3[BOARD_CELLS] = { 3649, 3645, 3645, 3645, 3645, 3645, 3645, 3650 };
	CHECK_EQ(cycle_result(4000, GAP10, after3).why, balpick::PIECE_HALVED);
}


TEST(piece_stays_within_its_limits)
{
	int little[BOARD_CELLS] = { 3640, 3645, 3645, 3645, 3645, 3645, 3645, 3650 };	// no change
	CHECK_EQ(cycle_result(1000, GAP10, little).piece, 2000u);
	int over[BOARD_CELLS] = { 3647, 3645, 3645, 3645, 3645, 3645, 3645, 3642 };
	balpick::PieceStep r = cycle_result(1000, GAP10, over);	// at min already
	CHECK_EQ(r.piece, 1000u);
	CHECK_EQ(r.why, balpick::PIECE_KEPT);
	balpick::PieceCfg c = balpick::PIECE_DEFAULT;
	c.max = 16000;
	CHECK_EQ(balpick::clamp_piece(64000, c), 16000u);
	CHECK_EQ(balpick::clamp_piece(500, c), 1000u);
}


TEST(piece_not_judged_on_a_gap_under_the_noise)
{
	// The two cells started 1 mV under the board's noise apart; whatever
	// came after (here an "overshoot" by 2.5 mV), the piece stays
	const int g = (int)balpick::PIECE_MIN_GAP_MV;
	const int near[BOARD_CELLS] = { 3615, 3616, 3616, 3616, 3613, 3614, 3616, 3615 + g - 1 };
	int after[BOARD_CELLS] = { 3619, 3616, 3616, 3616, 3613, 3614, 3616, 3613 };
	balpick::PieceStep r = cycle_result(2000, near, after);
	CHECK_EQ(r.why, balpick::PIECE_SMALL_GAP);
	CHECK_EQ(r.piece, 2000u);
	// Exactly the noise apart: judged
	const int at[BOARD_CELLS] = { 3614, 3615, 3615, 3615, 3615, 3615, 3615, 3614 + g };
	CHECK(cycle_result(2000, at, at).why == balpick::PIECE_DOUBLED);
}


TEST(piece_does_not_grow_past_a_full_fill)
{
	// The draw stopped at a full capacitor after 60 As, the piece was 128 As
	int little[BOARD_CELLS] = { 3640, 3645, 3645, 3645, 3645, 3645, 3645, 3650 };
	balpick::PieceStep r = cycle_result(128000, GAP10, little, true, 60000);
	CHECK_EQ(r.why, balpick::PIECE_AT_FULL);
	CHECK_EQ(r.piece, 60000u);
	// Under a fill and little effect: the next doubling still applies
	CHECK_EQ(cycle_result(30000, GAP10, little).piece, 60000u);
}


TEST(stop_threshold)
{
	CHECK_EQ(balpick::STOP_MIN_MV, 4u);	// the board's noise (3) + 1
	CHECK_EQ(balpick::stop_mv(3), 3u);	// never over the trigger
	CHECK_EQ(balpick::stop_mv(4), 4u);	// no gap near the noise
	CHECK_EQ(balpick::stop_mv(5), 4u);
	CHECK_EQ(balpick::stop_mv(6), 4u);
	CHECK_EQ(balpick::stop_mv(8), 6u);	// the 2 mV gap above it
	CHECK_EQ(balpick::stop_mv(10), 8u);
	CHECK_EQ(balpick::stop_mv(0), 1u);
}


TEST(equal_low_cells_are_pushed_into_in_turn)
{
	// The 100 A board, LFP at rest: cells 4 5 8 1 mV low, 1 3 7 high; one
	// target took every push. Now the low ones take turns
	int base[BOARD_CELLS] = { 3490, 3488, 3491, 3487, 3487, 3488, 3490, 3487 };
	balpick::State s;
	balpick::reset(s, N);
	for (int k = 0; k < balpick::SAMPLES; ++k)
		round(s, base);
	balpick::update(s);
	balpick::drew(s, s.hi);
	balpick::full(s);
	balpick::update(s);
	CHECK(s.pgroup & (1u << 3) && s.pgroup & (1u << 4) && s.pgroup & (1u << 7));
	CHECK(!(s.pgroup & ((1u << 0) | (1u << 2) | (1u << 6))));	// not the high ones
	int count[BOARD_CELLS] = {};
	for (int k = 0; k < 9; ++k) {
		round(s, base);
		++count[s.lo];
		balpick::pushed_into(s, s.lo);
	}
	CHECK(count[3] && count[4] && count[7]);			// each low one
	CHECK(!count[0] && !count[2] && !count[6]);			// no high one
}


TEST(a_push_target_over_the_mean_leaves)
{
	// Cells within the noise; the target reads higher with each push (as
	// cell 7 did): over the mean it's no longer pushed into
	int base[BOARD_CELLS] = { 3489, 3489, 3489, 3489, 3489, 3489, 3487, 3489 };
	balpick::State s;
	balpick::reset(s, N);
	for (int k = 0; k < balpick::SAMPLES; ++k)
		round(s, base);
	balpick::update(s);
	balpick::drew(s, s.hi);
	balpick::full(s);
	balpick::update(s);
	CHECK_EQ(s.lo, 6);
	int into7 = 0;
	for (int k = 0; k < 20; ++k) {
		if (s.lo == 6)
			++into7, base[6] += 1;	// each push lifts it 1 mV
		round(s, base);
		balpick::pushed_into(s, s.lo);
	}
	CHECK(into7 <= 8);	// left once its average (8 readings, lagging) passed the mean
	CHECK(!(s.pgroup >> 6 & 1));
	CHECK(s.lo != 6);
}
