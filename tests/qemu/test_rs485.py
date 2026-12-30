"""
RS485 on USART1: "JK BMS RS485 Modbus V1.0" (firmware/rs485.cpp, modbus.cpp).
The images are the Bluetooth frames 01 / 02 / 03 after their 6-byte head,
multi-byte fields big-endian
"""
import struct


def crc16(b):
    c = 0xffff
    for x in b:
        c ^= x
        for _ in range(8):
            c = (c >> 1) ^ 0xa001 if c & 1 else c >> 1
    return c


def mb(addr, fc, reg, count, data=None):
    f = bytearray([addr, fc]) + struct.pack(">HH", reg, count)
    if data is not None:
        f += bytes([len(data)]) + bytes(data)
    c = crc16(f)
    return bytes(f) + bytes([c & 0xff, c >> 8])


def crc_ok(r):
    return len(r) >= 4 and crc16(r[:-2]) == r[-2] | r[-1] << 8


def read(b, addr, reg, count):
    """The data of a 0x03 read, checked"""
    r = b.rs485_exchange(mb(addr, 0x03, reg, count))
    assert crc_ok(r) and r[:3] == bytes([addr, 0x03, count * 2]), r.hex(" ")
    return r[3:-2]


def frames(b):
    """Frames 01 and 03, as the app gets them"""
    n = len(b.frames)			# both may come in one read
    b.jk(0x96)
    return b.frame(0x01, 3, after=n), b.frame(0x03, 3, after=n)


def test_rs485_images_match_frames(board):
    b = board(rs485=True)
    b.wait(3)
    f1, f3 = frames(b)
    f2 = b.frame(0x02, 3)
    addr = f1[270]

    # Settings: the frame's words, each big-endian
    d = read(b, addr, 0x1000, 0x3c)
    for k in range(0, 120, 4):
        assert d[k:k + 4] == f1[6 + k:10 + k][::-1], hex(k)
    # 0x108: the device address
    assert read(b, addr, 0x1108, 2)[3] == addr

    # Live data: cells as u16 big-endian, as frame 02 has them (a new
    # measurement: within noise)
    cells = struct.unpack(">4H", read(b, addr, 0x1200, 4))
    ble = struct.unpack_from("<4H", f2, 6)
    assert all(mv > 2000 for mv in cells) and all(abs(a - c) <= 5 for a, c in zip(cells, ble)), (cells, ble)

    # Device info: the model, as text
    assert read(b, addr, 0x1400, 8) == f3[6:22]


def test_rs485_errors(board):
    b = board(rs485=True)
    b.wait(3)
    f1, _ = frames(b)
    addr = f1[270]
    other = (addr + 1) % 256
    assert b.rs485_exchange(mb(other, 0x03, 0x1000, 2)) == b""	# not its address

    def ex(req):
        r = b.rs485_exchange(req)
        assert crc_ok(r) and len(r) == 5 and r[0] == addr and r[1] == req[1] | 0x80, r.hex(" ")
        return r[2]

    bad = bytearray(mb(addr, 0x03, 0x1000, 2))
    bad[-1] ^= 0xff
    assert ex(bytes(bad)) == 4					# CRC
    assert ex(mb(addr, 0x04, 0x1000, 2)) == 1			# function
    assert ex(mb(addr, 0x03, 0x1000, 0x7c)) == 2			# too many
    assert ex(mb(addr, 0x03, 0x1001, 2)) == 2			# odd
    assert ex(mb(addr, 0x03, 0x1120, 0x10)) == 2			# past the image
    assert ex(mb(addr, 0x03, 0x1700, 2)) == 2			# no image there
    assert ex(mb(addr, 0x10, 0x1002, 2, bytes(4))) == 2		# no such register
    assert ex(mb(addr, 0x10, 0x1108, 1, bytes(2))) == 3		# wrong length
    assert ex(mb(addr, 0x10, 0x1108, 2, struct.pack(">I", 200))) == 3	# out of range


def test_rs485_writes(board):
    b = board(rs485=True)
    b.wait(3)
    f1, _ = frames(b)
    addr = f1[270]
    new = 5 if addr != 5 else 6

    # The device address: answered from the old one, then only the new
    req = mb(addr, 0x10, 0x1108, 2, struct.pack(">I", new))
    r = b.rs485_exchange(req)
    assert crc_ok(r) and r[:6] == req[:6], r.hex(" ")
    assert b.rs485_exchange(mb(addr, 0x03, 0x1000, 2)) == b""
    assert read(b, new, 0x1108, 2) == struct.pack(">I", new)

    # The monitor's frame requests: the frame, then the reply
    for reg, kind in ((0x161c, 0x03), (0x161e, 0x01), (0x1620, 0x02)):
        req = mb(new, 0x10, reg, 1, bytes(2))
        r = b.rs485_exchange(req)
        assert len(r) == 300 + 8, (hex(reg), len(r))
        assert r[:5] == bytes([0x55, 0xaa, 0xeb, 0x90, kind]) and sum(r[:299]) & 0xff == r[299]
        assert crc_ok(r[300:]) and r[300:306] == req[:6]


def test_rs485_update_request(board):
    b = board(rs485=True)
    b.wait(3)
    f1, _ = frames(b)
    addr = f1[270]
    req = mb(addr, 0x10, 0x1626, 1, bytes(2))
    r = b.rs485_exchange(req)
    assert crc_ok(r) and r[:6] == req[:6], r.hex(" ")
    b.until(lambda: "update mode (asked)" in b.output(), 5)


def control(b, send=b"", timeout=2.0):
    """Sends `send`, returns the last XMODEM control byte (ACK, NAK, CAN)
    the bootloader sent back, once the line went quiet"""
    r = b.rs485_exchange(send, quiet=0.03, timeout=timeout)
    ctl = [c for c in r if c in (0x06, 0x15, 0x18)]
    return ctl[-1] if ctl else None


def xblock(img, n):
    d = img[(n - 1) * 128:n * 128].ljust(128, b"\xff")
    return bytes([0x01, n & 0xff, 0xff - (n & 0xff)]) + d + bytes([sum(d) & 0xff])


def test_rs485_xmodem_update(board):
    """JK-BMS-MONITOR's update: 0x1626, then XMODEM to the bootloader"""
    import os
    root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    img = open(os.path.join(root, "firmware/jk-bms.bin"), "rb").read()
    b = board(rs485=True)
    b.wait(3)
    f1, _ = frames(b)
    addr = f1[270]
    b.rs485_exchange(mb(addr, 0x10, 0x1626, 1, bytes(2)))
    b.until(lambda: "update mode (asked)" in b.output(), 5)
    assert control(b) == 0x15				# NAK: go

    # A bad checksum: NAK, nothing written
    bad = bytearray(xblock(img, 1))
    bad[-1] ^= 0xff
    assert control(b, bytes(bad)) == 0x15

    blocks = (len(img) + 127) // 128
    for n in range(1, blocks + 1):
        for _ in range(3):
            r = control(b, xblock(img, n))
            if r == 0x06:
                break
            assert r == 0x15, (n, r)
        else:
            raise AssertionError(f"block {n} not taken")
        if n == 2:
            assert control(b, xblock(img, 2)) == 0x06	# a repeat (lost ACK): ACKed
    b.output(clear=True)
    assert control(b, b"\x04\x04\x04") == 0x06

    # Reset into the new application: it answers again
    b.until(lambda: "AT\r\n" in b.output(), 10)
    flash = open(b.flash, "rb").read()
    assert flash[0x2000:0x2000 + len(img)] == img
    b.wait(2)
    b.jk(0x97)
    assert b.frame(0x03, 3)


def test_rs485_xmodem_bad_image(board):
    """An image without a valid vector table: refused at EOT (CAN), the
    bootloader stays"""
    import os
    b = board(rs485=True)
    b.wait(3)
    f1, _ = frames(b)
    b.rs485_exchange(mb(f1[270], 0x10, 0x1626, 1, bytes(2)))
    b.until(lambda: "update mode (asked)" in b.output(), 5)
    assert control(b) == 0x15
    img = bytes(range(256)) * 2
    for n in range(1, 5):
        assert control(b, xblock(img, n)) == 0x06
    # CAN; its next NAK (every 100 ms) may already follow
    assert 0x18 in b.rs485_exchange(b"\x04", quiet=0.03, timeout=2.0)
    b.wait(1)
    assert control(b) == 0x15				# still waiting for a start
