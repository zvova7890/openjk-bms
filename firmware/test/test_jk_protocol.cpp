/*
 * The JK command parser (jk_protocol.cpp): an unfinished command forgotten
 * after a quiet link (ble.cpp, RX_STALE_MS) doesn't swallow the next one
 */

#include <string.h>

#include <string>
#include <vector>

#include "jk_protocol.h"
#include "testlib.h"

namespace
{

/* From a board log: the app's 0x96 at connect, whole, and with its 9th
 * byte (0x38) lost on the way */
const uint8_t GOOD[20] = { 0xaa, 0x55, 0x90, 0xeb, 0x96, 0x00, 0x36, 0x9d, 0x38, 0x35,
	0x76, 0x31, 0xa3, 0x23, 0x54, 0x74, 0x1e, 0xc1, 0x16, 0x7a };

int feed(jk::CommandParser &p, const uint8_t *b, int n, jk::Command &out)
{
	int got = 0;
	for (int i = 0; i < n; ++i)
		if (p.feed(b[i], out))
			++got;
	return got;
}

}


TEST(parser_reads_a_whole_command)
{
	jk::CommandParser p;
	jk::Command c;
	CHECK_EQ(feed(p, GOOD, 20, c), 1);
	CHECK_EQ(c.code, 0x96);
	CHECK_EQ(p.pending(), 0);
}


/* Without the drop: the short command takes the next one's 0xAA as its
 * last byte, and the next one is lost (its rest went to the console) */
TEST(parser_short_command_swallows_the_next_without_drop)
{
	jk::CommandParser p;
	jk::Command c;
	uint8_t shortcmd[19];
	memcpy(shortcmd, GOOD, 8);
	memcpy(shortcmd + 8, GOOD + 9, 11);
	CHECK_EQ(feed(p, shortcmd, 19, c), 0);
	CHECK_EQ(p.pending(), 19);
	CHECK_EQ(feed(p, GOOD, 20, c), 0);
	uint8_t bad[20];
	CHECK(p.take_bad(bad));
	CHECK_EQ(bad[19], 0xaa);
}


/* With it: the quiet link drops the short one, the next reads whole */
TEST(parser_drop_after_a_short_command)
{
	jk::CommandParser p;
	jk::Command c;
	uint8_t shortcmd[19];
	memcpy(shortcmd, GOOD, 8);
	memcpy(shortcmd + 8, GOOD + 9, 11);
	feed(p, shortcmd, 19, c);
	CHECK(p.busy());
	p.drop();
	CHECK(!p.busy());
	CHECK_EQ(p.pending(), 0);
	CHECK_EQ(feed(p, GOOD, 20, c), 1);
	CHECK_EQ(c.code, 0x96);
}


static uint8_t sum(const uint8_t *f, int n)
{
	uint8_t s = 0;
	for (int i = 0; i < n; ++i)
		s += f[i];
	return s;
}


TEST(ext_info_frame)
{
	uint8_t f[jk::FRAME_LEN];
	jk::ExtInfo info;
	info.caps = jk::EXT_CAP_CHARGE_LIMIT;
	info.build = "Dec  4 2026 01:00:00";
	info.cells = 8;
	jk::build_ext_info(f, 7, info);
	CHECK(f[0] == 0x55 && f[1] == 0xaa && f[2] == 0xeb && f[3] == 0x90);
	CHECK_EQ(f[4], jk::FRAME_EXT_INFO);
	CHECK_EQ(f[5], 7);
	CHECK(!memcmp(f + 6, "JKCUSTOM", 8));
	CHECK_EQ(f[14], jk::EXT_VERSION);
	CHECK_EQ(f[16], 1);
	CHECK(!strcmp((const char *)f + 20, "Dec  4 2026 01:00:00"));
	CHECK_EQ(f[44], 8);
	CHECK_EQ(f[jk::FRAME_LEN - 1], sum(f, jk::FRAME_LEN - 1));
}


TEST(ext_settings_frame)
{
	uint8_t f[jk::FRAME_LEN];
	jk::ExtSettings s;
	s.limit_kind = 2;
	s.upper_mv = 4100;
	s.lower_mv = 4000;
	s.mv_min = 2000;
	s.mv_max = 4500;
	s.armed = true;
	s.pack = 4;
	s.force = true;
	s.force_wait = 5;
	s.force_ended = 2;
	jk::build_ext_settings(f, 0, s);
	CHECK_EQ(f[4], jk::FRAME_EXT_SETTINGS);
	CHECK_EQ(f[6], 2);
	CHECK_EQ(f[9] | f[10] << 8, 4100);
	CHECK_EQ(f[11] | f[12] << 8, 4000);
	CHECK_EQ(f[13] | f[14] << 8, 2000);
	CHECK_EQ(f[15] | f[16] << 8, 4500);
	CHECK_EQ(f[17], 4);
	CHECK_EQ(f[23], 4);
	CHECK_EQ(f[24], 1);
	CHECK_EQ(f[25], 5);
	CHECK_EQ(f[26], 2);
	CHECK_EQ(f[jk::FRAME_LEN - 1], sum(f, jk::FRAME_LEN - 1));
}


TEST(ext_write_id_from_byte_10)
{
	const uint8_t c[20] = { 0xaa, 0x55, 0x90, 0xeb, jk::CMD_EXT_WRITE, 0x05,
		80, 65, 0, 0, jk::EXT_SET_LIMIT_SOC };
	uint8_t b[20];
	memcpy(b, c, 20);
	b[19] = sum(b, 19);
	jk::CommandParser p;
	jk::Command cmd;
	CHECK_EQ(feed(p, b, 20, cmd), 1);
	CHECK_EQ(cmd.code, jk::CMD_EXT_WRITE);
	CHECK_EQ(cmd.value, 80u | 65u << 8);
	CHECK_EQ(jk::ext_write_id(cmd), jk::EXT_SET_LIMIT_SOC);
}


TEST(device_info_carries_the_ext_marker)
{
	uint8_t f[jk::FRAME_LEN];
	uint8_t block[0x124] = {};
	for (int with = 0; with < 2; ++with) {
		jk::build_device_info(f, 0, 0, 0, with ? block : nullptr);
		CHECK(!memcmp(f + 206, "JKCUSTOM", 8));
		CHECK_EQ(f[214], jk::EXT_VERSION);
		CHECK_EQ(f[215] | f[216] << 8, (int)jk::EXT_CAPS);
		CHECK_EQ(f[217], 0);
		CHECK_EQ(f[jk::FRAME_LEN - 1], sum(f, jk::FRAME_LEN - 1));
	}
}


namespace
{

struct Fed
{
	int done = 0, bad = 0;
	std::string other;	// bytes not the frame's, in order (given back ones too)
};

Fed feed_frames(jk::FrameParser &p, const uint8_t *b, int n)
{
	Fed r;
	for (int i = 0; i < n; ++i) {
		jk::FrameParser::Result res = p.feed(b[i]);
		uint8_t back[4];
		int k = p.take_back(back);
		r.other.append((const char *)back, k);
		if (res == jk::FrameParser::NOT_OURS)
			r.other += (char)b[i];
		r.done += res == jk::FrameParser::DONE;
		r.bad += p.take_bad();
	}
	return r;
}

std::vector<uint8_t> import_frame(uint8_t type)
{
	std::vector<uint8_t> f(jk::FRAME_LEN);
	const uint8_t head[] = { 0x55, 0xaa, 0xeb, 0x90 };
	memcpy(f.data(), head, 4);
	f[4] = type;
	for (int i = 6; i < jk::FRAME_LEN - 1; ++i)
		f[i] = (uint8_t)(i * 7);
	f[jk::FRAME_LEN - 1] = sum(f.data(), jk::FRAME_LEN - 1);
	return f;
}

}


TEST(frame_parser_takes_a_whole_frame)
{
	uint8_t buf[jk::FRAME_LEN];
	jk::FrameParser p(buf);
	std::vector<uint8_t> f = import_frame(0x04);
	Fed r = feed_frames(p, f.data(), (int)f.size());
	CHECK_EQ(r.done, 1);
	CHECK_EQ((int)r.other.size(), 0);
	CHECK(!memcmp(buf, f.data(), f.size()));
	CHECK(!p.busy());
}


TEST(frame_parser_gives_console_text_back)
{
	// 'U' is the header's first byte: held, then given back in order
	uint8_t buf[jk::FRAME_LEN];
	jk::FrameParser p(buf);
	const char *text = "UUx U\x55\xaa" "abc\r";
	Fed r = feed_frames(p, (const uint8_t *)text, (int)strlen(text));
	CHECK(r.other == text);
	CHECK_EQ(r.done, 0);
	CHECK(!p.busy());
}


TEST(frame_parser_after_text_and_with_a_bad_sum)
{
	uint8_t buf[jk::FRAME_LEN];
	jk::FrameParser p(buf);
	std::vector<uint8_t> in = { 'U', 'U' };
	std::vector<uint8_t> f = import_frame(0x07);
	in.insert(in.end(), f.begin(), f.end());
	Fed r = feed_frames(p, in.data(), (int)in.size());
	CHECK_EQ(r.done, 1);
	CHECK(r.other == "UU");
	f[100] ^= 1;
	r = feed_frames(p, f.data(), (int)f.size());
	CHECK_EQ(r.done, 0);
	CHECK_EQ(r.bad, 1);
	CHECK(!p.busy());
}


/* The EEPROM blocks are read straight into the frame: built in place, the
 * same bytes as from a separate block, whatever the frame held */
TEST(blocks_built_in_place)
{
	uint8_t block[0x124], a[jk::FRAME_LEN], b[jk::FRAME_LEN];
	for (size_t k = 0; k < sizeof block; ++k)
		block[k] = (uint8_t)(k * 7 + 3);
	jk::Settings s;

	memset(a, 0x11, sizeof a);
	memset(b, 0xee, sizeof b);
	memcpy(b + 6, block, sizeof block);
	jk::build_settings(a, 5, s, block);
	jk::build_settings(b, 5, s, b + 6);
	CHECK(!memcmp(a, b, sizeof a));
	CHECK(a[4] == 0x01 && a[5] == 5 && a[6] == block[0]);

	memset(a, 0x11, sizeof a);
	memset(b, 0xee, sizeof b);
	memcpy(b + 6, block, sizeof block);
	jk::build_device_info(a, 9, 100, 3, block);
	jk::build_device_info(b, 9, 100, 3, b + 6);
	CHECK(!memcmp(a, b, sizeof a));
	CHECK(a[4] == 0x03 && a[5] == 9 && a[6] == block[0]);
}
