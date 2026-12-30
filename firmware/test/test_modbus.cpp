/*
 * JK BMS RS485 Modbus V1.0 (modbus.cpp): framing, the register table, the
 * data a write gives the Bluetooth command, the big-endian images
 */

#include <string.h>

#include <vector>

#include "modbus.h"
#include "testlib.h"

namespace
{

std::vector<uint8_t> frame(std::vector<uint8_t> f)
{
	uint16_t c = modbus::crc(f.data(), f.size());
	f.push_back((uint8_t)c);
	f.push_back((uint8_t)(c >> 8));
	return f;
}

uint8_t parse(const std::vector<uint8_t> &f, modbus::Request &r)
{
	return modbus::parse(f.data(), f.size(), r);
}

}


TEST(crc)
{
	// The monitor's device info request, as sniffed: CRC d3 cd
	const uint8_t f[] = { 0x01, 0x10, 0x16, 0x1c, 0x00, 0x01, 0x02, 0x00, 0x00 };
	CHECK_EQ(modbus::crc(f, sizeof f), 0xcdd3);
}


TEST(request_len)
{
	const uint8_t rd[] = { 1, 0x03, 0x12, 0x00, 0x00, 0x10, 0 };
	const uint8_t wr[] = { 1, 0x10, 0x10, 0x00, 0x00, 0x02, 4 };
	const uint8_t imp[] = { 1, 0x10, 0x16, 0x2c, 0x00, 0x01, 2 };
	CHECK_EQ(modbus::request_len(rd, 6), 0u);
	CHECK_EQ(modbus::request_len(rd, 7), 8u);
	CHECK_EQ(modbus::request_len(wr, 7), 13u);
	CHECK_EQ(modbus::request_len(imp, 7), 311u);
}


TEST(register_table)
{
	modbus::Reg r;
	CHECK(modbus::find_reg(0x1000, r) && r.code == 0x01 && r.len == 4);
	CHECK(modbus::find_reg(0x1084, r) && r.code == 0x22);
	CHECK(modbus::find_reg(0x1088, r) && r.code == 0x23);
	CHECK(modbus::find_reg(0x1104, r) && r.code == 0x23);
	CHECK(modbus::find_reg(0x1108, r) && r.code == 0x24 && r.len == 4);
	CHECK(modbus::find_reg(0x1428, r) && r.code == 0x9b && r.len == 12);
	CHECK(modbus::find_reg(0x1626, r) && r.code == 0xff && r.len == 2);
	CHECK(!modbus::find_reg(0x1002, r));
	CHECK(!modbus::find_reg(0x1106, r));
	CHECK(!modbus::find_reg(0x1630, r));
}


TEST(write_data)
{
	jk::Command c;
	modbus::Reg r;
	// A word: big-endian on the line, the command's value as the app's
	const uint8_t w[] = { 0x00, 0x00, 0x10, 0x68 };
	modbus::find_reg(0x1008, r);
	modbus::to_command(r, w, c);
	CHECK_EQ(c.code, 0x03);
	CHECK_EQ(c.value, 4200u);
	CHECK(c.raw[0] == 0xaa && c.raw[4] == 0x03 && c.raw[6] == 0x68 && c.raw[7] == 0x10);
	uint8_t sum = 0;
	for (int i = 0; i < jk::COMMAND_LEN - 1; ++i)
		sum += c.raw[i];
	CHECK_EQ(c.raw[jk::COMMAND_LEN - 1], sum);

	// A cell's wire resistance: the cell from the register
	modbus::find_reg(0x1090, r);
	modbus::to_command(r, w, c);
	CHECK_EQ(c.code, 0x23);
	CHECK_EQ(c.raw[10], 2);

	// Text: as it comes
	const uint8_t name[12] = { 'T', 'e', 's', 't', 'P', 'a', 'c', 'k' };
	modbus::find_reg(0x1428, r);
	modbus::to_command(r, name, c);
	CHECK(!memcmp(c.raw + 6, "TestPack", 9));

	// Two bytes: as they come, but for a few codes a big-endian u16
	const uint8_t h[] = { 0x01, 0x02 };
	modbus::find_reg(0x1114, r);	// 0xbe
	modbus::to_command(r, h, c);
	CHECK(c.raw[6] == 0x02 && c.raw[7] == 0x01);
	modbus::find_reg(0x1116, r);	// 0xbf
	modbus::to_command(r, h, c);
	CHECK(c.raw[6] == 0x01 && c.raw[7] == 0x02);
}


TEST(parse)
{
	modbus::Request r;
	CHECK_EQ(parse(frame({ 1, 0x03, 0x12, 0x00, 0x00, 0x10 }), r), 0);
	CHECK(r.reg == 0x1200 && r.count == 0x10 && r.address == 1);

	auto bad = frame({ 1, 0x03, 0x12, 0x00, 0x00, 0x10 });
	bad.back() ^= 1;
	CHECK_EQ(parse(bad, r), modbus::EX_CRC);
	CHECK_EQ(parse(frame({ 1, 0x06, 0x10, 0x00, 0x00, 0x01 }), r), modbus::EX_FUNCTION);
	CHECK_EQ(parse(frame({ 1, 0x03, 0x10, 0x01, 0x00, 0x01 }), r), modbus::EX_ADDRESS);
	CHECK_EQ(parse(frame({ 1, 0x03, 0x10, 0x00, 0x00, 0x7c }), r), modbus::EX_ADDRESS);
	CHECK_EQ(parse(frame({ 1, 0x03, 0x11, 0x20, 0x00, 0x03 }), r), modbus::EX_ADDRESS);	// past 0x124
	CHECK_EQ(parse(frame({ 1, 0x03, 0x11, 0x20, 0x00, 0x02 }), r), 0);
	CHECK_EQ(parse(frame({ 1, 0x03, 0x16, 0x00, 0x00, 0x01 }), r), modbus::EX_ADDRESS);

	auto w = frame({ 1, 0x10, 0x10, 0x08, 0x00, 0x02, 4, 0, 0, 0x10, 0x68 });
	CHECK_EQ(parse(w, r), 0);	// r.data points into w
	CHECK(r.data_len == 4 && r.data[3] == 0x68);
	CHECK_EQ(parse(frame({ 1, 0x10, 0x10, 0x08, 0x00, 0x01, 2, 0, 0 }), r), modbus::EX_VALUE);
	CHECK_EQ(parse(frame({ 1, 0x10, 0x10, 0x02, 0x00, 0x02, 4, 0, 0, 0, 0 }), r), modbus::EX_ADDRESS);
}


TEST(images)
{
	uint8_t p[modbus::IMAGE_LEN];
	for (int i = 0; i < modbus::IMAGE_LEN; ++i)
		p[i] = (uint8_t)i;
	modbus::to_image(modbus::LIVE, p);
	CHECK(p[0] == 1 && p[1] == 0);			// cell 0, u16
	CHECK(p[0x40] == 0x43 && p[0x43] == 0x40);	// u32
	CHECK_EQ(p[0x48], 0x48);			// bytes stay
	CHECK(p[0xe0] == 0xe1 && p[0xe1] == 0xe0);	// stock's slip, swapped here

	for (int i = 0; i < modbus::IMAGE_LEN; ++i)
		p[i] = (uint8_t)i;
	modbus::to_image(modbus::SETTINGS, p);
	CHECK(p[0x108] == 0x0b && p[0x10b] == 0x08);	// the address word
	CHECK(p[0x114] == 0x15 && p[0x115] == 0x14);
	CHECK_EQ(p[0x116], 0x16);

	for (int i = 0; i < modbus::IMAGE_LEN; ++i)
		p[i] = (uint8_t)i;
	modbus::to_image(modbus::DEVICE_INFO, p);
	CHECK_EQ(p[0], 0);				// the model, text
	CHECK(p[0x20] == 0x23 && p[0x23] == 0x20);	// run time
}


TEST(reply_in_place)
{
	uint8_t buf[16] = {};
	for (int i = 0; i < 4; ++i)
		buf[3 + i] = (uint8_t)(0x10 + i);
	size_t n = modbus::reply_read(buf, 7, buf + 3, 2);
	CHECK_EQ(n, 9u);
	CHECK(buf[0] == 7 && buf[1] == 3 && buf[2] == 4 && buf[3] == 0x10 && buf[6] == 0x13);
	CHECK_EQ(modbus::crc(buf, 9), 0);		// a frame with its CRC sums to 0
}
