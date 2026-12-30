#include <string.h>

#include "modbus.h"

namespace modbus {

uint16_t crc(const uint8_t *p, size_t n)
{
	uint16_t c = 0xffff;
	while (n--) {
		c ^= *p++;
		for (int k = 0; k < 8; ++k)
			c = c & 1 ? (c >> 1) ^ 0xa001 : c >> 1;
	}
	return c;
}


size_t request_len(const uint8_t *p, size_t n)
{
	if (n < 7)
		return 0;
	if (p[1] != 0x10)
		return 8;
	// Stock: the settings import's 300 bytes don't fit the count byte
	if (p[2] == 0x16 && p[3] == 0x2c)
		return 311;
	return 9 + (size_t)p[6];
}


/* Multi-byte fields, as stock's image builders swap them: runs of count
 * fields of size bytes from offset */
struct Run
{
	uint16_t offset;
	uint8_t count, size;
};

static const Run SETTINGS_MAP[] = {
	{ 0x000, 69, 4 }, { 0x114, 1, 2 },
};
/* 0xe0: stock swaps 0xda a second time where 0xe0 would be; swapped here */
static const Run LIVE_MAP[] = {
	{ 0x000, 32, 2 }, { 0x040, 1, 4 }, { 0x044, 2, 2 }, { 0x04a, 33, 2 }, { 0x08c, 4, 4 },
	{ 0x09c, 2, 2 }, { 0x0a0, 1, 4 }, { 0x0a4, 1, 2 }, { 0x0a8, 4, 4 }, { 0x0ba, 1, 2 },
	{ 0x0bc, 1, 4 }, { 0x0c2, 7, 2 }, { 0x0d4, 4, 2 }, { 0x0dc, 1, 4 }, { 0x0e0, 4, 2 },
	{ 0x0f0, 2, 4 }, { 0x0f8, 4, 2 }, { 0x100, 3, 4 }, { 0x110, 1, 2 },
};
static const Run DEVICE_INFO_MAP[] = {
	{ 0x020, 2, 4 }, { 0x0b0, 1, 2 }, { 0x0e8, 7, 4 },
};

static void swap(uint8_t *p, int size)
{
	for (int a = 0, b = size - 1; a < b; ++a, --b) {
		uint8_t t = p[a];
		p[a] = p[b];
		p[b] = t;
	}
}

void to_image(Image which, uint8_t *payload)
{
	const Run *m;
	size_t n;
	switch (which) {
	case SETTINGS:
		m = SETTINGS_MAP, n = sizeof SETTINGS_MAP / sizeof *m;
		break;
	case LIVE:
		m = LIVE_MAP, n = sizeof LIVE_MAP / sizeof *m;
		break;
	default:
		m = DEVICE_INFO_MAP, n = sizeof DEVICE_INFO_MAP / sizeof *m;
		break;
	}
	for (size_t i = 0; i < n; ++i)
		for (int k = 0; k < m[i].count; ++k)
			swap(payload + m[i].offset + k * m[i].size, m[i].size);
}


/* Stock's write table past the settings words (0x08016f6c): register,
 * data bytes, Bluetooth code */
static const Reg TABLE[] = {
	{ 0x1108, 4, 0x24 }, { 0x110c, 4, 0x25 }, { 0x1110, 4, 0x26 },
	{ 0x1114, 2, 0xbe }, { 0x1116, 2, 0xbf }, { 0x1118, 2, 0x39 }, { 0x1122, 2, 0xc6 },
	{ 0x1428, 12, 0x9b }, { 0x1438, 12, 0x9c }, { 0x1448, 8, 0x9e }, { 0x1460, 12, 0x9f },
	{ 0x1470, 12, 0xa0 }, { 0x1480, 12, 0xa2 }, { 0x14b0, 2, 0xa4 }, { 0x14b2, 2, 0xc0 },
	{ 0x14d4, 2, 0xa8 }, { 0x14e4, 2, 0xc1 }, { 0x14e6, 2, 0xab }, { 0x14e8, 4, 0xac },
	{ 0x14ec, 4, 0xad }, { 0x14f0, 4, 0xae }, { 0x14f4, 4, 0xaf }, { 0x14f8, 4, 0xb0 },
	{ 0x14fc, 4, 0xb1 }, { 0x1500, 4, 0xb2 }, { 0x1504, 2, 0xc2 }, { 0x1506, 2, 0xb5 },
	{ 0x1508, 2, 0xb6 }, { 0x1510, 2, 0xc7 },
	{ 0x1600, 4, 0x64 }, { 0x1604, 2, 0x65 }, { 0x1606, 4, 0x67 }, { 0x160a, 2, 0x68 },
	{ 0x160c, 2, 0x69 }, { 0x160e, 2, 0x6a }, { 0x1610, 2, 0x6b }, { 0x1612, 4, 0x6c },
	{ 0x1616, 2, 0x66 }, { 0x1618, 2, 0x9d }, { 0x161a, 2, 0xa3 }, { 0x161c, 2, 0x97 },
	{ 0x161e, 2, 0x96 }, { 0x1620, 2, 0xc3 }, { 0x1622, 2, 0xa7 }, { 0x1624, 2, 0xa1 },
	{ 0x1626, 2, 0xff }, { 0x1628, 2, 0xc4 }, { 0x162a, 2, 0xfe }, { 0x162c, 2, 0xc5 },
};

bool find_reg(uint16_t reg, Reg &out)
{
	// The settings words: 0x1000 + 4 (code - 1), codes 0x01..0x22; then
	// one word per cell, all code 0x23
	if (reg >= 0x1000 && reg < 0x1108 && !(reg & 3)) {
		out.reg = reg;
		out.len = 4;
		out.code = reg < 0x1088 ? (uint8_t)((reg - 0x1000) / 4 + 1) : 0x23;
		return true;
	}
	for (const Reg &r : TABLE)
		if (r.reg == reg) {
			out = r;
			return true;
		}
	return false;
}


void to_command(const Reg &r, const uint8_t *data, jk::Command &cmd)
{
	uint8_t *f = cmd.raw;
	memset(f, 0, jk::COMMAND_LEN);
	f[0] = 0xaa, f[1] = 0x55, f[2] = 0x90, f[3] = 0xeb;
	f[4] = r.code;
	f[5] = r.len;
	uint8_t *d = f + 6;
	if (r.len > 4) {
		memcpy(d, data, r.len < jk::COMMAND_LEN - 7 ? r.len : jk::COMMAND_LEN - 7);
	} else if (r.len > 2) {
		d[0] = data[3], d[1] = data[2], d[2] = data[1], d[3] = data[0];
	} else if (r.code == 0xbe || r.code == 0xa4 || r.code == 0xc4 || r.code == 0xfe || r.code == 0xb5) {
		d[0] = data[1], d[1] = data[0];
	} else {
		memcpy(d, data, r.len);
	}
	if (r.code == 0x23)
		d[4] = (uint8_t)((r.reg - 0x1088) / 4);	// the cell
	uint8_t sum = 0;
	for (int i = 0; i < jk::COMMAND_LEN - 1; ++i)
		sum += f[i];
	f[jk::COMMAND_LEN - 1] = sum;
	cmd.code = r.code;
	cmd.length = r.len;
	cmd.value = d[0] | d[1] << 8 | d[2] << 16 | (uint32_t)d[3] << 24;
}


uint8_t parse(const uint8_t *p, size_t n, Request &r)
{
	memset(&r, 0, sizeof r);
	if (n < 4)
		return EX_CRC;
	r.address = p[0];
	r.function = p[1];
	uint16_t c = crc(p, n - 2);
	if (p[n - 2] != (c & 0xff) || p[n - 1] != c >> 8)
		return EX_CRC;
	if (n < 8)
		return EX_FUNCTION;
	r.reg = (uint16_t)(p[2] << 8 | p[3]);
	r.count = (uint16_t)(p[4] << 8 | p[5]);
	if (r.count == 0 || r.count >= 0x7c || (r.reg & 1))
		return EX_ADDRESS;
	if (r.function == 0x03) {
		if (n != 8 || r.reg < 0x1000 || r.reg >= 0x1600)
			return EX_ADDRESS;
		Image which;
		uint16_t offset;
		read_place(r.reg, which, offset);
		if (offset + 2u * r.count > IMAGE_LEN)
			return EX_ADDRESS;
		return 0;
	}
	if (r.function != 0x10)
		return EX_FUNCTION;
	Reg t;
	if (!find_reg(r.reg, t))
		return EX_ADDRESS;
	if (t.code == 0xc5)
		return EX_ADDRESS;		// the settings import: not here
	if (r.count * 2u != t.len || p[6] != t.len || n != 9u + t.len)
		return EX_VALUE;
	r.data = p + 7;
	r.data_len = p[6];
	return 0;
}


void read_place(uint16_t reg, Image &which, uint16_t &offset)
{
	if (reg >= 0x1400) {
		which = DEVICE_INFO;
		offset = (uint16_t)(reg - 0x1400);
	} else if (reg >= 0x1200) {
		which = LIVE;
		offset = (uint16_t)(reg - 0x1200);
	} else {
		which = SETTINGS;
		offset = (uint16_t)(reg - 0x1000);
	}
}


static size_t end(uint8_t *out, size_t n)
{
	uint16_t c = crc(out, n);
	out[n] = (uint8_t)c;
	out[n + 1] = (uint8_t)(c >> 8);
	return n + 2;
}

size_t reply_read(uint8_t *out, uint8_t address, const uint8_t *data, uint16_t count)
{
	memmove(out + 3, data, count * 2u);
	out[0] = address;
	out[1] = 0x03;
	out[2] = (uint8_t)(count * 2);
	return end(out, 3 + count * 2u);
}

size_t reply_write(uint8_t *out, uint8_t address, uint16_t reg, uint16_t count)
{
	out[0] = address;
	out[1] = 0x10;
	out[2] = (uint8_t)(reg >> 8);
	out[3] = (uint8_t)reg;
	out[4] = (uint8_t)(count >> 8);
	out[5] = (uint8_t)count;
	return end(out, 6);
}

size_t reply_error(uint8_t *out, uint8_t address, uint8_t function, uint8_t ex)
{
	out[0] = address;
	out[1] = (uint8_t)(function | 0x80);
	out[2] = ex;
	return end(out, 3);
}

}
