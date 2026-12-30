"""Firmware updates in QEMU: the flash model (stm32f1-flash) erases and
programs the flash file, so the bootloader's protocol (docs/update.md, as
tools/ble-update.py speaks it) runs as on the board, and what it wrote
boots after a reset, or after QEMU is stopped and started again (a power
cut)."""

import os
import struct
import zlib

from conftest import ROOT
from jkqemu import Board

HELLO, ERASE, WRITE, FINISH, BOOT = 1, 2, 3, 4, 5
CHUNK = 232
FW = os.path.join(ROOT, "firmware/jk-bms.bin")
BOOT_BIN = os.path.join(ROOT, "bootloader/bootloader.bin")


def crc16(data, crc=0xffff):
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xffff if crc & 0x8000 else (crc << 1) & 0xffff
    return crc


class Loader:
    """The bootloader's side of the link, one request at a time"""

    def __init__(self, b):
        self.b = b

    def request(self, cmd, payload=b"", timeout=3):
        body = bytes([cmd, len(payload)]) + payload
        with self.b.lock:
            start = len(self.b.text)	# all of USART2 less JK frames
        self.b.write(b"\xb1\x7e" + body + struct.pack("<H", crc16(body)))
        found = []

        def reply():
            with self.b.lock:
                # plus what the reader holds back: a tail that may start a JK
                # frame (55, 55 AA, ...), e.g. a CRC byte 0x55
                buf = bytes(self.b.text[start:]) + bytes(self.b.buf)
            i = buf.find(b"\xb1\x7e")
            while i >= 0 and len(buf) >= i + 4:
                n = buf[i + 3]
                if len(buf) < i + 6 + n:
                    return False
                rb = buf[i + 2:i + 4 + n]
                if rb[0] == cmd | 0x80 and crc16(rb) == buf[i + 4 + n] | buf[i + 5 + n] << 8:
                    found.append((rb[2], rb[3:]))
                    return True
                i = buf.find(b"\xb1\x7e", i + 2)
            return False
        self.b.until(reply, timeout)
        return found[0]

    def ok(self, cmd, payload=b"", timeout=3):
        status, data = self.request(cmd, payload, timeout)
        assert status == 0, f"command {cmd}: status {status}"
        return data

    def hello(self):
        version, app, app_max, page, valid = struct.unpack_from("<BIIHB", self.ok(HELLO))
        return {"version": version, "app": app, "valid": valid}

    def enter(self):
        """Into the bootloader from the running application (0xFF, as the app)"""
        self.b.jk(0xff)
        self.b.wait(1.5)
        return self.hello()

    def write_image(self, image, upto=None):
        self.ok(ERASE, struct.pack("<I", len(image)), timeout=10)
        for off in range(0, len(image) if upto is None else upto, CHUNK):
            data = image[off:off + CHUNK]
            status, rep = self.request(WRITE, struct.pack("<I", off) + data)
            assert status == 0 and struct.unpack_from("<I", rep)[0] == off, (off, status)

    def finish(self, image):
        self.ok(FINISH, struct.pack("<II", len(image), zlib.crc32(image)))


def new_image():
    """The application with a tail the flash didn't have: proof it was written"""
    with open(FW, "rb") as f:
        image = f.read()
    image += bytes(range(256)) * 2
    return image + b"\xff" * (len(image) % 2)


def running(b):
    return "d 00:" in b.console("uptime", quiet=0.5)


def test_update_writes_and_boots(tmp_path):
    flash = str(tmp_path / "flash.bin")
    image = new_image()
    with Board(flash=flash, cells=3300) as b:
        b.wait(3)
        assert running(b)
        up = Loader(b)
        h = up.enter()
        assert h["app"] == 0x08002000 and h["valid"] == 1
        up.write_image(image)
        up.finish(image)
        assert b.flash_bytes()[0x2000:0x2000 + len(image)] == image
        # every half-word but the erased-looking ones (0xffff: skipped)
        words = sum(image[i:i + 2] != b"\xff\xff" for i in range(0, len(image), 2))
        assert b.get("programs", path="/machine/soc/flash") >= words
        up.request(BOOT)
        b.wait(3)
        assert running(b)
        # A system reset keeps it (no loader puts the old image back)
        b.qmp.cmd("system_reset")
        b.wait(3)
        assert running(b)
    with open(flash, "rb") as f:
        assert f.read()[0x2000:0x2000 + len(image)] == image


def test_update_cut_halfway_then_finished(tmp_path):
    """Power cut in the middle: the bootloader keeps the first word back until
    the CRC matched, so the next start stays in it, and the update can run again"""
    flash = str(tmp_path / "flash.bin")
    image = new_image()
    with Board(flash=flash, cells=3300) as b:
        b.wait(3)
        up = Loader(b)
        up.enter()
        up.write_image(image, upto=len(image) // 2)
    with Board(flash=flash, cells=3300) as b:		# power back
        b.wait(2)
        up = Loader(b)
        b.phone = True				# no AT answers: the bootloader's frames only
        h = up.hello()
        assert h["valid"] == 0
        up.write_image(image)
        up.finish(image)
        up.request(BOOT)
        b.wait(3)
        assert running(b)


# ---- recovery (docs/update.md, "Recovery"): the bootloader's watchdog,
# its rescue count in BKP_DR1, the button held at the start

SOC = "/machine/soc"


def dr1(b):
    """BKP_DR1: 5aa5 update asked, b0nn starts counted towards rescue"""
    r = b.qmp.cmd("human-monitor-command", **{"command-line": "xp /1wx 0x40006c04"})
    return int(r.split(":")[1].split()[0], 16) & 0xffff


def lsi(hz):
    return ["-global", f"stm32f103-soc.lsi-hz={hz}"]


def why(up):
    return up.ok(HELLO)[16]


def hanging_image(path):
    """The bootloader, then an application that hangs at once (b .)"""
    with open(BOOT_BIN, "rb") as f:
        boot = f.read().ljust(0x2000, b"\xff")
    app = struct.pack("<II", 0x20001000, 0x08002009) + b"\xfe\xe7"
    with open(path, "wb") as f:
        f.write(boot + app)
    return str(path)


def test_rescue_after_starts_that_failed(tmp_path):
    """A hang: the bootloader's watchdog ends each start; after three the
    bootloader stays (rescue) and takes a new application"""
    with Board(image=hanging_image(tmp_path / "hang.bin"), cells=3300,
               qemu_args=lsi(400000)) as b:	# its 26 s as 2.6 s
        b.phone = True				# the bootloader's frames only
        b.until(lambda: "update mode (rescue)" in b.output(), timeout=60)
        assert b.vclock() > 3 * 2.6 * 0.9	# three starts, each to its watchdog
        assert b.output().count("update mode") == 1
        assert dr1(b) == 0			# counting starts again
        b.set(path=SOC, lsi_hz=40000)
        up = Loader(b)
        assert why(up) == 2
        image = new_image()
        up.write_image(image)
        up.finish(image)
        up.request(BOOT)
        b.wait(3)
        assert running(b)
        assert dr1(b) == 0xb001			# one start, not yet a good one


def test_firmware_feeds_the_bootloaders_watchdog(tmp_path):
    """The fast end of the LSI (the 26 s as 17 s): no watchdog reset while the
    firmware starts; its own after a minute, which also clears the count. A
    reboot that's meant doesn't count"""
    # sleep=off: the idle minute passes at once, not in real time
    with Board(flash=str(tmp_path / "flash.bin"), cells=3300, qemu_args=lsi(60000),
               icount="shift=4,sleep=off") as b:
        b.wait(5)
        assert dr1(b) == 0xb001
        b.console("reboot")
        b.wait(5)
        assert dr1(b) == 0xb001			# the reboot cleared it first
        b.wait(62)
        assert "update mode" not in b.output()
        log = b.console("log", quiet=1)
        assert "reset: watchdog" not in log and "watchdog: on" in log
        assert dr1(b) == 0


def test_button_held_at_start(tmp_path):
    """Held 3 s while it starts: update mode; a short press: the firmware"""
    flash = str(tmp_path / "flash.bin")
    with Board(flash=flash, cells=3300, button=True) as b:
        b.phone = True
        b.until(lambda: "update mode (button)" in b.output(), timeout=10)
        b.set(button=False)
        up = Loader(b)
        assert why(up) == 2 + 1
        up.request(BOOT)
        b.wait(3)
        assert running(b)
    with Board(flash=flash, cells=3300, button=True) as b:
        b.wait(1)
        b.set(button=False)
        b.wait(3)
        assert running(b)
        assert "update mode" not in b.output()
