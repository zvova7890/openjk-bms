#ifndef MODBUS_H
#define MODBUS_H

#include <stddef.h>
#include <stdint.h>

#include "jk_protocol.h"

/*
 * "JK BMS RS485 Modbus V1.0" (the app's protocol 001), as stock V21.02 has
 * it on USART1 (protocol table entry 1: detector 0x080108e6, handler
 * 0x08010886; docs/protocol.md): Modbus RTU, 115200 8N1.
 *
 * - Requests to this board's device address (setting 66) only; replies
 *   carry it. A bad CRC gets exception 4, as stock
 * - 0x03 read: three images, the Bluetooth frames 01, 02 and 03 without
 *   their 6-byte head, multi-byte fields big-endian (swap maps, from stock
 *   0x080101a2, 0x0800ff4e, 0x0801031e). The register number is a byte
 *   offset: 0x1000 + n settings, 0x1200 + n live data, 0x1400 + n device
 *   info. Even, up to 123 registers, inside the image's 292 bytes
 * - 0x10 write: stock's table of registers (0x08016f6c), each a Bluetooth
 *   command code and a data length; the count must be the length / 2. Data
 *   as stock (0x080105b8): over 4 bytes as they come (text), 3..4 bytes a
 *   big-endian u32, 2 bytes as they come except codes 0xbe, 0xa4, 0xc4,
 *   0xfe, 0xb5 (a big-endian u16). Code 0x23 (a cell's wire resistance):
 *   the cell from the register
 *
 * Exceptions (function | 0x80, then): 1 function, 2 register, 3 value
 * (the command refused), 4 CRC.
 */

namespace modbus {

constexpr int IMAGE_LEN = 0x124;	// the frames' 292 bytes after the head

enum : uint8_t {
	EX_FUNCTION = 1,
	EX_ADDRESS = 2,
	EX_VALUE = 3,
	EX_CRC = 4,
};

enum Image : uint8_t { SETTINGS, LIVE, DEVICE_INFO };

uint16_t crc(const uint8_t *p, size_t n);

/* A request's whole length from its first bytes, as stock's detector:
 * 0x10 9 + byte count, else 8. 0 until there are 7 bytes */
size_t request_len(const uint8_t *p, size_t n);

/* Turns a Bluetooth frame's payload (f + 6, IMAGE_LEN bytes) into the
 * Modbus image, in place */
void to_image(Image which, uint8_t *payload);

/* The register table entry for a write, or false */
struct Reg
{
	uint16_t reg;
	uint8_t len;		// data bytes
	uint8_t code;		// the Bluetooth command
};
bool find_reg(uint16_t reg, Reg &out);

/* A write's data into a Bluetooth command (code, length, value, raw as
 * the app sends it) */
void to_command(const Reg &r, const uint8_t *data, jk::Command &cmd);

/* What a request asks */
struct Request
{
	uint8_t address;
	uint8_t function;
	uint16_t reg;
	uint16_t count;
	const uint8_t *data;	// 0x10: the data bytes
	uint8_t data_len;
};

/* Checks the CRC and the request (stock 0x08010490): 0 ok, else the
 * exception. r filled as far as it got (address and function always) */
uint8_t parse(const uint8_t *p, size_t n, Request &r);

/* For a read: which image and the byte offset in it */
void read_place(uint16_t reg, Image &which, uint16_t &offset);

/* Replies into out, returns the length. A read's data may overlap out
 * (in place: out = data - 3, and 2 bytes free after the data) */
size_t reply_read(uint8_t *out, uint8_t address, const uint8_t *data, uint16_t count);
size_t reply_write(uint8_t *out, uint8_t address, uint16_t reg, uint16_t count);
size_t reply_error(uint8_t *out, uint8_t address, uint8_t function, uint8_t ex);

}

#endif
