#include <stdint.h>
#include <string.h>

#include "balance_pick.h"

namespace balpick
{

void reset(State &s, int cells)
{
	memset(&s, 0, sizeof s);
	s.cells = cells < 0 ? 0 : cells > BOARD_CELLS ? BOARD_CELLS : cells;
	s.hi = s.lo = s.lead = s.plead = -1;
}


void clear_samples(State &s)
{
	s.count = 0;
	s.pos = 0;
}


void sample(State &s, const uint32_t mv[])
{
	for (int n = 0; n < s.cells; ++n)
		s.ring[n][s.pos] = (uint16_t)(mv[n] > 0xffff ? 0xffff : mv[n]);
	s.pos = (s.pos + 1) % SAMPLES;
	if (s.count < SAMPLES)
		++s.count;
}


uint32_t avg_x8(const State &s, int n)
{
	if (!s.count || n < 0 || n >= s.cells)
		return 0;
	uint32_t sum = 0;
	for (int k = 0; k < s.count; ++k)
		sum += s.ring[n][k];
	return (sum * 8 + (uint32_t)s.count / 2) / (uint32_t)s.count;
}


uint32_t max_mv(const State &s)
{
	uint32_t m = 0;
	for (int n = 0; n < s.cells; ++n)
		if (avg_x8(s, n) > m)
			m = avg_x8(s, n);
	return (m + 4) / 8;
}


uint32_t min_mv(const State &s)
{
	uint32_t m = 0xffffffffu;
	for (int n = 0; n < s.cells; ++n)
		if (avg_x8(s, n) < m)
			m = avg_x8(s, n);
	return s.cells ? (m + 4) / 8 : 0;
}


uint32_t spread_x8(const State &s)
{
	if (!s.count || s.cells < 2)
		return 0;
	uint32_t hi = 0, lo = 0xffffffffu;
	for (int n = 0; n < s.cells; ++n) {
		uint32_t a = avg_x8(s, n);
		if (a > hi)
			hi = a;
		if (a < lo)
			lo = a;
	}
	return hi - lo;
}


/* The best cell: the highest (want_high) or lowest average, among those
 * allowed and not skip; -1: none */
static int best(const State &s, bool want_high, uint32_t not_allowed, int skip)
{
	int b = -1;
	for (int n = 0; n < s.cells; ++n) {
		if (n == skip || (not_allowed >> n & 1))
			continue;
		if (b < 0 || (want_high ? avg_x8(s, n) > avg_x8(s, b) : avg_x8(s, n) < avg_x8(s, b)))
			b = n;
	}
	return b;
}


/* A push target: the lowest under the mean (an average over it only
 * widens the spread) not drawn from and not in the draw group; else one
 * under the mean not drawn from (in the group, not reached yet); else
 * the lowest, the source aside */
static int push_pick(const State &s, uint32_t mean)
{
	uint32_t over = 0;
	for (int n = 0; n < s.cells; ++n)
		if (avg_x8(s, n) > mean)
			over |= 1u << n;
	int l = best(s, false, s.drawn | s.group | over, s.hi);
	if (l < 0)
		l = best(s, false, s.drawn | over, s.hi);
	if (l < 0)
		l = best(s, false, 0, s.hi);
	return l;
}


void update(State &s)
{
	if (!s.count || s.cells < 2)
		return;
	const uint32_t margin = MARGIN_MV * 8;

	// Draw group: formed before the cycle's first draw, then kept until
	// the capacitor is empty (a drawn cell sags: re-picked, the draw hopped
	// over every cell and the masks left only one push target, the same
	// cell every cycle). Its lead: sticky, not one pushed into since full
	if (!s.drawn) {
		int h = best(s, true, s.pushed, -1);
		if (h < 0)
			h = best(s, true, 0, -1);
		int lead = s.lead;
		if (lead < 0 || lead >= s.cells || (s.pushed >> lead & 1) || avg_x8(s, h) > avg_x8(s, lead) + margin)
			lead = h;
		// The others within the noise of it, in the upper half
		int low = best(s, false, 0, -1);
		uint32_t top = avg_x8(s, lead), floor_x8 = avg_x8(s, low);
		uint32_t near = BOARD_CELL_NOISE_MV * 8;
		uint32_t g = 1u << lead;
		for (int n = 0; n < s.cells; ++n) {
			uint32_t a = avg_x8(s, n);
			if (n != lead && !(s.pushed >> n & 1) && a + near >= top && a * 2 > top + floor_x8)
				g |= 1u << n;
		}
		// The turns go on from the last cycle's next cell if it's still in:
		// a piece ending part way round doesn't favour the first ones
		if (s.hi < 0 || s.hi >= s.cells || !(g >> s.hi & 1))
			s.hi = lead;
		s.lead = lead;
		s.group = g;
	}

	// Push group: formed until the phase's first push (nothing pushed
	// into since full), of cells not drawn from since empty, not in the
	// draw group; then kept, less any cell over the mean
	uint32_t no_push = s.drawn | s.group;
	uint64_t sum = 0;
	for (int n = 0; n < s.cells; ++n)
		sum += avg_x8(s, n);
	uint32_t mean = (uint32_t)(sum / (uint64_t)s.cells);
	if (!s.pushed) {
		int low = push_pick(s, mean);
		int high = best(s, true, 0, -1);
		uint32_t floor_x8 = avg_x8(s, low), top = avg_x8(s, high);
		uint32_t near = BOARD_CELL_NOISE_MV * 8;
		uint32_t g = 1u << low;
		for (int n = 0; n < s.cells; ++n) {
			uint32_t a = avg_x8(s, n);
			if (n != low && n != s.hi && !(no_push >> n & 1) && a <= floor_x8 + near
			    && a * 2 < top + floor_x8 && a <= mean)
				g |= 1u << n;
		}
		s.pgroup = g;
		s.plead = low;
		// Turns go on from the last phase's next cell if it's still in
		if (s.lo < 0 || s.lo >= s.cells || !(g >> s.lo & 1))
			s.lo = low;
		return;
	}
	// Pushing: a target over the mean leaves; the next in turn, else the
	// lowest left
	if (s.lo >= 0 && s.lo < s.cells && (s.pgroup >> s.lo & 1) && avg_x8(s, s.lo) <= mean)
		return;
	if (s.lo >= 0 && s.lo < s.cells)
		s.pgroup &= ~(1u << s.lo);
	int next = -1;
	for (int k = 1; k <= s.cells && s.lo >= 0; ++k) {
		int m = (s.lo + k) % s.cells;
		if ((s.pgroup >> m & 1) && avg_x8(s, m) <= mean) {
			next = m;
			break;
		}
		s.pgroup &= ~(1u << m);
	}
	if (next < 0) {
		next = push_pick(s, mean);
		s.pgroup = 1u << next;
	}
	s.lo = next;
}


void drew(State &s, int n)
{
	if (n < 0 || n >= BOARD_CELLS)
		return;
	s.drawn |= 1u << n;
	if (!(s.group >> n & 1))
		return;
	// The group's next cell, round from n
	for (int k = 1; k <= s.cells; ++k) {
		int m = (n + k) % s.cells;
		if (s.group >> m & 1) {
			s.hi = m;
			return;
		}
	}
}


void pushed_into(State &s, int n)
{
	if (n < 0 || n >= BOARD_CELLS)
		return;
	s.pushed |= 1u << n;
	if (!(s.pgroup >> n & 1))
		return;
	// The push group's next cell, round from n
	for (int k = 1; k <= s.cells; ++k) {
		int m = (n + k) % s.cells;
		if (s.pgroup >> m & 1) {
			s.lo = m;
			return;
		}
	}
}


void full(State &s)
{
	s.pushed = 0;
}


void empty(State &s)
{
	s.drawn = 0;
	s.group = 0;
}


void restart(State &s)
{
	s.drawn = s.pushed = s.group = s.pgroup = 0;
	s.hi = s.lo = s.lead = s.plead = -1;
	update(s);
}


uint32_t clamp_piece(uint32_t piece, const PieceCfg &c)
{
	uint32_t hi = c.max ? c.max : PIECE_CAP_MAS;
	if (piece > hi)
		piece = hi;
	if (piece < c.min)
		piece = c.min;
	return piece;
}


PieceStep adapt_piece(uint32_t piece, const PieceCfg &c, const uint32_t start_x8[], const State &s,
	int src, int dst, bool ended_full, uint32_t drawn)
{
	PieceStep r = { piece, PIECE_KEPT, 0 };
	if (src < 0 || dst < 0 || src >= s.cells || dst >= s.cells || src == dst) {
		r.piece = clamp_piece(piece, c);
		return r;
	}
	const int32_t margin = MARGIN_MV * 8;
	int32_t before = (int32_t)start_x8[src] - (int32_t)start_x8[dst];
	int32_t a_src = (int32_t)avg_x8(s, src), a_dst = (int32_t)avg_x8(s, dst);
	int32_t after = a_src - a_dst;
	if (before < (int32_t)(PIECE_MIN_GAP_MV * 8)) {
		// Under the noise: nothing to judge on
		r.piece = clamp_piece(piece, c);
		r.why = PIECE_SMALL_GAP;
		return r;
	}
	r.closed_pct = (int)((before - after) * 100 / before);

	// The source now clearly under the target, or under every other cell
	// (it was the highest); the target clearly over every other cell
	int32_t lowest_rest = INT32_MAX, highest_rest = INT32_MIN;
	for (int n = 0; n < s.cells; ++n) {
		if (n == src || n == dst)
			continue;
		int32_t a = (int32_t)avg_x8(s, n);
		if (a < lowest_rest)
			lowest_rest = a;
		if (a > highest_rest)
			highest_rest = a;
	}
	bool over = after < -margin;
	if (lowest_rest != INT32_MAX)	// more than the two cells
		over = over || a_src + margin < lowest_rest || a_dst > highest_rest + margin;
	if (over) {
		r.piece = piece / 2;
		r.why = PIECE_HALVED;
	} else if (ended_full) {
		if (drawn < piece) {
			r.piece = drawn;
			r.why = PIECE_AT_FULL;
		}
	} else if (r.closed_pct < (int)c.grow_pct) {
		r.piece = piece * 2;
		r.why = PIECE_DOUBLED;
	}
	r.piece = clamp_piece(r.piece, c);
	if (r.piece == piece && r.why != PIECE_KEPT)
		r.why = PIECE_KEPT;	// at a limit already
	return r;
}


uint32_t stop_mv(uint32_t trigger)
{
	uint32_t t = trigger > HYST_MV ? trigger - HYST_MV : 0;
	if (t < STOP_MIN_MV)
		t = STOP_MIN_MV;	// over the noise: a spread within it is done
	if (t > trigger)
		t = trigger;		// a low trigger: no gap, it stops under it
	return t ? t : 1;
}

}
