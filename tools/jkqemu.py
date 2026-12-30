"""
The JK_BD4A8S4P board in QEMU, for tests (tests/qemu/) and scripts.

The "jk-bd4a8s4p" machine (docs/qemu.md) runs the firmware with the board
around it: 74HC595s, the EEPROM, cells on the ADC, the aux chip's frames,
the comparators, the balancer and a pack. This drives it from Python:
board properties over QMP (cells, load current, temperatures, faults), the
console and the JK app protocol on USART2, the time in QEMU's virtual clock.

    from jkqemu import Board

    with Board(eeprom="backup/eeprom-2026-11-30.bin", cells=3300) as b:
        b.wait(5)                        # virtual seconds
        print(b.console("status"))
        b.set(load_ma=-3000)             # a load: flows once discharge is on
        info = b.cell_info()             # the app's frame 02, decoded
        b.set(short_ok=False)            # the short-circuit comparator trips
        b.until(lambda: not b.discharge_on(), 2)

The EEPROM file is copied: the run never writes the original. Without one
the EEPROM is blank (0xFF), as a new chip.
"""

import os
import re
import select
import shutil
import socket
import json
import struct
import subprocess
import tempfile
import threading
import time
import tty

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LOCAL_QEMU = os.path.join(ROOT, "qemu/src/qemu-11.1.4/build-f103/qemu-system-arm")

CELLS = 8
FRAME_HEAD = b"\x55\xaa\xeb\x90"	# BMS -> app, 300 bytes
FRAME_LEN = 300


def find_qemu(arg=None):
    for q in (arg, os.environ.get("QEMU"), LOCAL_QEMU if os.path.exists(LOCAL_QEMU) else None,
              shutil.which("qemu-system-arm")):
        if q:
            return q
    raise FileNotFoundError("no qemu-system-arm: QEMU= or build qemu/ (docs/qemu.md)")


def qemu_board():
    """tools/qemu-board.py as a module (its helpers)"""
    import importlib.util
    spec = importlib.util.spec_from_file_location("qemu_board", os.path.join(ROOT, "tools/qemu-board.py"))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def request(code, value=0, data=None):
    """An app -> BMS frame: AA 55 90 EB, code, len, 13 data bytes, sum"""
    if data is None:
        data = struct.pack("<I", value & 0xffffffff)
    data = bytes(data)[:13]
    f = bytearray(b"\xaa\x55\x90\xeb") + bytes([code, len(data)]) + data.ljust(13, b"\0")
    f.append(sum(f) & 0xff)
    return bytes(f)


def decode_cell_info(f):
    """Frame 02 (docs/protocol.md, "02 cell info") as a dict"""
    u16 = lambda o: struct.unpack_from("<H", f, o)[0]
    i16 = lambda o: struct.unpack_from("<h", f, o)[0]
    u32 = lambda o: struct.unpack_from("<I", f, o)[0]
    i32 = lambda o: struct.unpack_from("<i", f, o)[0]
    return {
        "cells": [u16(6 + 2 * n) for n in range(32)],
        "cell_status": u32(70),
        "avg_mv": u16(74), "delta_mv": u16(76),
        "max_cell": f[78], "min_cell": f[79],
        "wire_mohm": [u16(80 + 2 * n) for n in range(32)],
        "mos_temp": i16(144) / 10,
        "wire_status": u32(146),
        "pack_mv": u32(150), "power_mw": u32(154), "current_ma": i32(158),
        "temp1": i16(162) / 10, "temp2": i16(164) / 10,
        "alarms": u32(166),
        "balance_ma": i16(170), "balance_state": f[172],
        "balance_draw": f[282], "balance_push": f[283],	# extension, from 1; 0 none
        "raw": bytes(f),
    }


class Qmp:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX)
        for _ in range(200):
            try:
                self.s.connect(path)
                break
            except OSError:
                time.sleep(0.02)
        else:
            raise RuntimeError(f"QMP: no socket {path}")
        self.f = self.s.makefile("rw")
        json.loads(self.f.readline())			# greeting
        self.cmd("qmp_capabilities")

    def cmd(self, name, **args):
        self.f.write(json.dumps({"execute": name, "arguments": args}) + "\n")
        self.f.flush()
        while True:
            r = json.loads(self.f.readline())
            if "return" in r:
                return r["return"]
            if "error" in r:
                raise RuntimeError(f"QMP {name} {args}: {r['error'].get('desc')}")
            # an event: skip

    def close(self):
        self.s.close()


RAM_20K_END = 0x20000000 + 20 * 1024


def machine_for(flash):
    """The QEMU machine for a flash image: jk-b1a8s10p (32 KB of RAM) when
    the bootloader's or the application's stack is past 20 KB (a
    JK_B1A8S10P build, firmware/mcu/*/chip.h), jk-b1a8s10p-20k for a
    JK_B1A8S10P build with the stack in 20 KB (MCU=HK32F103CBT6A), else
    jk-bd4a8s4p"""
    with open(flash, "rb") as f:
        d = f.read(0x2260)
    sps = [struct.unpack_from("<I", d, o)[0] for o in (0, 0x2000) if len(d) >= o + 4]
    big = any(RAM_20K_END < sp <= 0x20000000 + 64 * 1024 for sp in sps)
    if big:
        return "jk-b1a8s10p"
    # the firmware-info header's model (fw_info, main.cpp)
    return "jk-b1a8s10p-20k" if d[0x2250:0x225b] == b"JK-B1A8S10P" else "jk-bd4a8s4p"


class Board:
    """One QEMU run of the board. image: the whole flash in one file instead of
    fw + boot; uid: the chip's UID; flash: the flash file, kept (made from
    image or boot + fw when
    missing; default a temp one). Board properties as keywords: cells (one mV for all, or 8), and
    any /machine/board property with _ for - (load_ma, temp4, short_ok,
    mv_per_ah, wire_mohm2, noise_mv, vdda_mv, ...). machine: the QEMU
    machine, else from the flash (machine_for())"""

    def __init__(self, fw=None, boot=None, image=None, eeprom=None, uid=None, qemu=None,
                 icount=True, qemu_args=(), log=None, flash=None, machine=None, rs485=False,
                 **props):
        self.fw = fw or os.path.join(ROOT, "firmware/jk-bms.bin")
        self.boot = boot or os.path.join(ROOT, "bootloader/bootloader.bin")
        self.image = image
        self.eeprom_src = eeprom
        self.flash = flash
        self.uid = uid
        self.qemu = find_qemu(qemu)
        self.icount = icount
        self.name_answer = b"OK\r\n"	# the module's answer to AT+NAME
        self.qemu_args = list(qemu_args)
        self.log_path = log
        self.props = props
        self.rs485 = rs485	# USART1 on a pty too (rs485_exchange())
        self.fd485 = None
        self.machine = machine
        self.p = None
        self.tmp = None
        self.buf = bytearray()			# everything from USART2
        self.text = bytearray()			# the same less JK frames
        self.frames = []			# JK frames, in order
        self.lock = threading.Condition()
        # The Bluetooth module (as tools/ble-bridge.py): "OK" to AT lines while
        # no phone is connected, nothing once one is. The first jk() request
        # connects one. Stock firmware gives up on a module that never answers
        self.phone = False
        self._line = bytearray()

    # -- lifetime --------------------------------------------------------

    def __enter__(self):
        self.start()
        return self

    def __exit__(self, *a):
        self.stop()

    def start(self):
        self.tmp = tempfile.mkdtemp(prefix="jkqemu-")
        self.eeprom = os.path.join(self.tmp, "eeprom.bin")
        if self.eeprom_src:
            shutil.copyfile(self.eeprom_src, self.eeprom)
        qmp = os.path.join(self.tmp, "qmp.sock")
        # The flash: a file the chip erases and programs, kept over resets
        if not self.flash:
            self.flash = os.path.join(self.tmp, "flash.bin")
        self.flash = os.path.abspath(self.flash)
        if not os.path.exists(self.flash):
            qemu_board().make_flash(self.flash, self.image, None if self.image else self.boot,
                                    None if self.image else self.fw)
        cmd = [self.qemu, "-M", self.machine or machine_for(self.flash), "-nographic",
               "-monitor", "none", "-qmp", f"unix:{qmp},server=on,wait=off",
               "-serial", "pty" if self.rs485 else "null", "-serial", "pty", "-serial", "null",
               "-global", f"gpio-i2c-eeprom.file={self.eeprom}", "-S"]
        cmd += ["-global", f"stm32f1-flash.file={self.flash}"]
        if self.uid:
            cmd += ["-global", f"stm32f103-soc.uid={self.uid}"]
        # True: shift=auto; a string: the -icount option as given; the
        # environment's JKQEMU_ICOUNT overrides both (one run, to try)
        icount = os.environ.get("JKQEMU_ICOUNT") if self.icount else None
        icount = icount or (self.icount if isinstance(self.icount, str) else "shift=auto")
        if self.icount:
            cmd += ["-icount", icount]
        if self.log_path:
            cmd += ["-d", "guest_errors,unimp", "-D", self.log_path]
        cmd += self.qemu_args
        self.p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  stdin=subprocess.DEVNULL, text=True)
        ptys = {}
        for line in self.p.stdout:
            m = re.search(r"(/dev/pts/\d+) \(label serial(\d)\)", line)
            if m:
                ptys[m.group(2)] = m.group(1)
                if "1" in ptys:
                    break
        if "1" not in ptys or (self.rs485 and "0" not in ptys):
            self.p.wait()
            raise RuntimeError("qemu ended before its pty")
        self.fd = os.open(ptys["1"], os.O_RDWR | os.O_NOCTTY)
        tty.setraw(self.fd)
        if self.rs485:
            self.fd485 = os.open(ptys["0"], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
            tty.setraw(self.fd485)
        self.qmp = Qmp(qmp)
        cells = self.props.pop("cells", None)
        if cells is not None:
            cells = [cells] * CELLS if isinstance(cells, int) else list(cells)
            for n, mv in enumerate(cells):
                self.set(**{f"cell{n}": mv})
        self.set(**self.props)
        self.running = True
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()
        self.qmp.cmd("cont")

    def stop(self):
        self.running = False
        if self.p:
            if self.p.poll() is None:
                try:
                    self.qmp.cmd("quit")
                except Exception:
                    pass
                try:
                    self.p.wait(5)
                except subprocess.TimeoutExpired:
                    self.p.kill()
                    self.p.wait()
            for fd in (self.fd, self.fd485):
                try:
                    if fd is not None:
                        os.close(fd)
                except OSError:
                    pass
        if self.tmp and not os.environ.get("JKQEMU_KEEP"):
            shutil.rmtree(self.tmp, ignore_errors=True)

    def rs485_exchange(self, data, quiet=0.05, timeout=1.0):
        """Sends data on USART1 (rs485=True), returns what came back: from
        the first byte until nothing more for `quiet` virtual s, or all of it
        after `timeout`"""
        try:
            while os.read(self.fd485, 4096):
                pass			# what came before
        except BlockingIOError:
            pass
        os.write(self.fd485, data)
        got = bytearray()
        end = self.vclock() + timeout
        seen = None
        while self.alive():
            select.select([self.fd485], [], [], 0.02)
            try:
                chunk = os.read(self.fd485, 4096)
            except BlockingIOError:
                chunk = b""
            now = self.vclock()
            if chunk:
                got += chunk
                seen = now
            elif seen is not None and now - seen >= quiet:
                break
            if now >= end:
                break
        return bytes(got)

    def alive(self):
        """False once QEMU ended (the board switched itself off)"""
        return self.p.poll() is None

    # -- USART2 ---------------------------------------------------------

    def _read(self):
        while self.running:
            try:
                r, _, _ = select.select([self.fd], [], [], 0.1)
                if not r:
                    continue
                d = os.read(self.fd, 4096)
            except OSError:
                break
            with self.lock:
                self.buf += d
                self._split()
                self.lock.notify_all()
            self._module(d)

    def _module(self, data):
        for c in data:
            if c == 0x0a:
                if self._line.startswith(b"AT") and not self.phone:
                    # AT+NAME: name_answer (the real modules: an empty line)
                    answer = self.name_answer if self._line.startswith(b"AT+NAME") else b"OK\r\n"
                    try:
                        os.write(self.fd, answer)
                    except OSError:
                        pass
                self._line.clear()
            elif len(self._line) < 64:
                self._line.append(c)

    def _split(self):
        """Moves complete JK frames out of the text"""
        self.text += self.buf
        self.buf.clear()
        while True:
            i = self.text.find(FRAME_HEAD)
            if i < 0:
                # keep a partial header at the end for the next read
                for k in (3, 2, 1):
                    if self.text.endswith(FRAME_HEAD[:k]):
                        self.buf += self.text[-k:]
                        del self.text[-k:]
                        break
                return
            if len(self.text) - i < FRAME_LEN:
                self.buf += self.text[i:]
                del self.text[i:]
                return
            f = bytes(self.text[i:i + FRAME_LEN])
            del self.text[i:i + FRAME_LEN]
            if sum(f[:-1]) & 0xff == f[-1]:
                self.frames.append(f)

    def write(self, data):
        if isinstance(data, str):
            data = data.encode()
        os.write(self.fd, data)

    def output(self, clear=False):
        """The text so far (console replies, log, AT lines)"""
        with self.lock:
            t = self.text.decode(errors="replace")
            if clear:
                self.text.clear()
            return t

    def console(self, line, quiet=0.3, timeout=3):
        """A console command; its output: from the first byte until nothing more
        came for `quiet` virtual s (all of it after `timeout`)"""
        self.output(clear=True)
        self.write(line + "\r")
        end = self.vclock() + timeout
        last, seen = len(self.output()), self.vclock()
        while self.alive():
            time.sleep(0.02)
            now, n = self.vclock(), len(self.output())
            if n != last:
                last, seen = n, now
            elif n and now - seen >= quiet:
                break
            if now >= end:
                break
        return self.output(clear=True)

    def expect(self, pattern, timeout=5):
        """Waits (virtual s) for text matching pattern; the match"""
        rx = re.compile(pattern)
        m = None
        self.until(lambda: (m := rx.search(self.output())) is not None, timeout)
        return rx.search(self.output())

    def jk(self, code, value=0, data=None):
        """An app request (docs/protocol.md); a phone is connected from now on"""
        self.phone = True
        self.write(request(code, value, data))

    def frame(self, kind, timeout=3, after=None):
        """The next JK frame of this type (01 settings, 02 cell info, 03 device
        info, ...) from frame number `after` on (default: the next new one)"""
        start = len(self.frames) if after is None else after
        found = []

        def got():
            for f in self.frames[start:]:
                if f[4] == kind:
                    found.append(f)
                    return True
            return False
        self.until(got, timeout)
        return found[0]

    def cell_info(self, timeout=3):
        """Frame 02, decoded: asks for it (0x97, 0x96: the original's order) once,
        then takes the next one"""
        if not getattr(self, "_streaming", False):
            self.jk(0x97)
            self.wait(0.2)
            self.jk(0x96)
            self._streaming = True
        return decode_cell_info(self.frame(0x02, timeout))

    # -- board and time --------------------------------------------------

    def get(self, prop, path="/machine/board"):
        return self.qmp.cmd("qom-get", path=path, property=prop)

    def set(self, path="/machine/board", **props):
        for k, v in props.items():
            self.qmp.cmd("qom-set", path=path, property=k.replace("_", "-"), value=v)

    def vclock(self):
        """QEMU's virtual clock, s"""
        return self.get("vclock-ms") / 1000

    def wait(self, seconds):
        """Lets `seconds` of virtual time pass"""
        end = self.vclock() + seconds
        while self.alive() and self.vclock() < end:
            time.sleep(min(0.05, max(end - self.vclock(), 0.005)))

    def until(self, cond, timeout=5, poll=0.05):
        """Until cond() is true, at most timeout virtual s; TimeoutError past it"""
        end = self.vclock() + timeout
        while True:
            if cond():
                return
            if not self.alive():
                raise RuntimeError(f"qemu ended ({self.p.returncode})")
            if self.vclock() >= end:
                raise TimeoutError(f"not within {timeout} s (virtual)")
            time.sleep(poll)

    def pin(self, port, pin):
        """A pin's level, port 'A'..'E'"""
        n = "ABCDE".index(port.upper())
        return bool(self.get("levels", f"/machine/soc/gpio[{n}]") >> pin & 1)

    def sr(self):
        """The 74HC595 outputs"""
        return self.get("outputs", "/machine/board/sr")

    def charge_on(self):
        return self.pin("A", 12)

    def discharge_on(self):
        return not self.pin("B", 5)

    def flash_bytes(self):
        """The flash file: every erase and program is in it once done"""
        with open(self.flash, "rb") as f:
            return f.read()

    def eeprom_bytes(self):
        """The EEPROM file as last written (saved at each write's STOP)"""
        with open(self.eeprom, "rb") as f:
            return f.read()
