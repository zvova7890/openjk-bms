#!/usr/bin/env python3
"""Firmware update over Bluetooth (docs/update.md).

    ./ble-update.py -a <address> ../firmware/jk-bms.bin
    ./ble-update.py -a <address> --bootloader ../bootloader/bootloader.bin

Asks the running firmware to reboot into the bootloader (JK command 0xFF,
as the original), or finds the bootloader already waiting, then erases,
writes and checks the image and starts it. The Bluetooth link stays up
while the board resets. The image must be linked at 0x08002000.

--bootloader: a new bootloader (linked at 0x08000000, up to 8 KB).
It goes into the bootloader's RAM first and is
checked there; then the bootloader rewrites itself, about 0.2 s in which
a power loss leaves no bootloader (SWD then). Afterwards the tool goes
back into the bootloader, compares its CRC and starts the application.
--foreign: the new bootloader isn't this project's (the stock one, first 8 KB of a
read-out): no HELLO to check afterwards, the tool prints what arrives in
the first seconds instead (the stock one: its banner, then XMODEM NAKs).

--wait SECONDS: keeps connecting and asking until a bootloader answers,
for a board that can't be asked (docs/update.md, "Recovery"): one in its
rescue window after starts that failed, or held in the bootloader by the
button. It still asks the firmware now and then, in case it can answer.

--port DEV instead of -a: the same over a serial device, the Bluetooth
module's UART (USART2, 115200): QEMU's pty for it (tools/qemu-board.py,
USART2, without --ble), or a USB-UART on the module's lines.

--xmodem: for development, not supported: an application for a board that
kept the stock bootloader. Have an SWD probe at hand.

An application's model (its header) is compared with the board's (device
info, frame 03) before anything is erased, as JK-BMS-MONITOR does; another
one stops here. --force: flash it anyway. A board already in the bootloader
can't be asked, and a bootloader image doesn't name its model: only a note.
"""

import argparse
import asyncio
import struct
import sys
import time
import zlib

try:
    from bleak import BleakClient
    from bleak.exc import BleakError
except ImportError:             # --port needs no Bluetooth
    BleakClient = None
    class BleakError(Exception):
        pass

CHAR = "0000ffe1-0000-1000-8000-00805f9b34fb"
BLE_CHUNK = 20          # bytes per write: the module's packet
DATA_CHUNK = 232        # image bytes per WRITE frame (payload up to 240)
WINDOW = 4              # WRITEs in flight (bootloader v2: DMA receive)
RESEND_S = 2.0

HELLO, ERASE, WRITE, FINISH, BOOT, SELF, INSTALL = 1, 2, 3, 4, 5, 6, 7
BOOT_ADDR, BOOT_SIZE = 0x08000000, 0x2000
RAM_MAX = 0x20000000 + 64 * 1024   # the most RAM an MCU has (firmware/mcu/*/chip.h)
STATUS = {0: "ok", 1: "bad arguments", 2: "not erased", 3: "verify failed",
          4: "flash error", 5: "unknown command", 6: "CRC mismatch",
          7: "not an image for this address"}


def crc16(data, crc=0xffff):
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xffff if crc & 0x8000 else (crc << 1) & 0xffff
    return crc


def frame(cmd, payload=b""):
    body = bytes([cmd, len(payload)]) + payload
    return b"\xb1\x7e" + body + struct.pack("<H", crc16(body))


def jk_command(code):
    f = bytearray([0xaa, 0x55, 0x90, 0xeb, code, 0]) + bytes(13)
    f.append(sum(f) & 0xff)
    return bytes(f)


class Link:
    def __init__(self, client):
        self.client = client
        self.rx = bytearray()
        self.chunks = []        # as they came, for XMODEM's replies
        self.event = asyncio.Event()

    def feed(self, _, data):
        self.rx.extend(data)
        self.chunks.append(bytes(data))
        del self.chunks[:-64]
        self.event.set()

    async def write(self, data):
        for i in range(0, len(data), BLE_CHUNK):
            await self.client.write_gatt_char(CHAR, data[i:i + BLE_CHUNK], response=False)

    def take_any(self):
        """The next complete reply: (cmd, status, data), or None"""
        while True:
            i = self.rx.find(b"\xb1\x7e")
            if i < 0:
                del self.rx[:max(0, len(self.rx) - 1)]
                return None
            del self.rx[:i]
            if len(self.rx) < 4:
                return None
            n = self.rx[3]
            if len(self.rx) < 6 + n:
                return None
            body, crc = bytes(self.rx[2:4 + n]), self.rx[4 + n] | self.rx[5 + n] << 8
            if crc16(body) != crc or not body[0] & 0x80 or n < 1:
                del self.rx[:2]     # not a reply: look further
                continue
            del self.rx[:6 + n]
            return body[0] & 0x7f, body[2], body[3:]

    def take_reply(self, cmd):
        while True:
            r = self.take_any()
            if r is None or r[0] == cmd:
                return r and r[1:]

    async def wait_rx(self, timeout):
        self.event.clear()
        try:
            await asyncio.wait_for(self.event.wait(), timeout)
        except asyncio.TimeoutError:
            pass

    async def request(self, cmd, payload=b"", timeout=2.0, tries=3):
        for _ in range(tries):
            self.rx.clear()
            await self.write(frame(cmd, payload))
            end = time.monotonic() + timeout
            while time.monotonic() < end:
                r = self.take_reply(cmd)
                if r:
                    return r
                await self.wait_rx(end - time.monotonic())
        return None


class SerialClient:
    """What Link and main use of BleakClient, over a serial device"""
    def __init__(self, port):
        import serial
        self.ser = serial.Serial(port, 115200, timeout=0)
        self.ser.reset_input_buffer()
        self.is_connected = True
        self.notify = None

    async def __aenter__(self):
        return self

    async def __aexit__(self, *_):
        asyncio.get_running_loop().remove_reader(self.ser.fileno())
        self.ser.close()

    async def start_notify(self, _char, cb):
        self.notify = cb
        asyncio.get_running_loop().add_reader(self.ser.fileno(), self._readable)

    def _readable(self):
        try:
            data = self.ser.read(4096)
        except OSError:         # the pty's other end went away (QEMU ended)
            data = b""
        if not data:
            self.is_connected = False
            asyncio.get_running_loop().remove_reader(self.ser.fileno())
            return
        self.notify(None, bytearray(data))

    async def write_gatt_char(self, _char, data, response=False):
        if not self.is_connected:
            raise OSError("serial port closed")
        self.ser.write(data)
        # As the module's UART: 115200 baud, about 87 us a byte
        await asyncio.sleep(len(data) * 10 / 115200)


XSOH, XEOT, XACK, XNAK, XCAN = 0x01, 0x04, 0x06, 0x15, 0x18
XBLOCK = 128


def x_control(link, strict=False):
    """The last ACK, NAK or CAN that came, or None; clears what came.
    strict, while the firmware may still talk (its frames can hold those
    bytes): only from short reads of their own. The bootloader's text has
    none, so after that any read counts (an ACK can share one with text)"""
    got = None
    for c in link.chunks:
        if strict and len(c) > 4:
            continue
        for b in c:
            if b in (XACK, XNAK, XCAN):
                got = b
    link.chunks.clear()
    return got


async def x_wait(link, timeout, strict=False):
    end = time.monotonic() + timeout
    while True:
        # First what came already: the reply often does while the block
        # is still being written
        if link.chunks:
            await asyncio.sleep(0.02)   # what comes with it
            c = x_control(link, strict)
            if c is not None:
                return c
        if time.monotonic() >= end:
            return None
        await link.wait_rx(min(0.1, end - time.monotonic()))


async def xmodem(link, image, wait):
    link.chunks.clear()
    if await x_wait(link, 1.0, strict=True) != XNAK:
        print("asking the firmware for the bootloader (0xFF)")
        deadline = time.monotonic() + max(wait or 0, 10)
        while True:
            await link.write(jk_command(0xff))
            # The firmware resets about 0.1 s later; then only NAKs come
            await asyncio.sleep(1.0)
            link.chunks.clear()
            if await x_wait(link, 2.0, strict=True) == XNAK:
                break
            if time.monotonic() > deadline:
                sys.exit("no NAK: no XMODEM bootloader on this link (this project's: without --xmodem)")
    print("bootloader waiting (XMODEM)")

    total = (len(image) + XBLOCK - 1) // XBLOCK
    t0 = time.monotonic()
    for n in range(total):
        data = image[n * XBLOCK:(n + 1) * XBLOCK].ljust(XBLOCK, b"\xff")
        num = (n + 1) & 0xff
        frame = bytes([XSOH, num, 0xff - num]) + data + bytes([sum(data) & 0xff])
        for tries in range(10 if n else 30):
            if n == 0 and tries and await x_wait(link, 3.0) != XNAK:
                continue
            link.chunks.clear()
            await link.write(frame)
            sent = time.monotonic()
            # The first block may wait on erasing its page
            r = await x_wait(link, 5.0 if n else 10.0)
            # Block 1: NAKs are stock's beacon while it waits, one sent
            # before the block arrived isn't about it. A resend it already
            # took would be a duplicate, which stock cancels
            while n == 0 and r == XNAK and time.monotonic() - sent < 1.0:
                r = await x_wait(link, 10.0 - (time.monotonic() - sent))
            if r == XACK:
                break
            # Block 1 after the window: stock's NAKs only last ~100 ms
            # without its flag (a board that resets, a broken application),
            # then CAN; the next start's NAKs come again
            if r == XCAN and n:
                sys.exit(f"\nthe bootloader cancelled at block {n + 1}/{total}")
        else:
            sys.exit(f"\nblock {n + 1}/{total}: no ACK after 10 tries")
        if n % 8 == 7 or n == total - 1:
            done = min((n + 1) * XBLOCK, len(image))
            print(f"\r  {100 * (n + 1) // total:3d} %  {done}/{len(image)}"
                  f"  {done / 1024 / (time.monotonic() - t0):.1f} KB/s", end="", flush=True)
    print()
    for _ in range(3):
        link.chunks.clear()
        await link.write(bytes([XEOT]))
        r = await x_wait(link, 2.0)
        if r == XACK:
            break
        if r == XCAN:
            sys.exit("the bootloader refused the image at the end")
    else:
        sys.exit("no ACK to EOT")
    print("done: the bootloader starts it")


def check(r, what):
    if r is None:
        sys.exit(f"{what}: no reply")
    if r[0] != 0:
        sys.exit(f"{what}: {STATUS.get(r[0], r[0])}")
    return r[1]


def image_model(image):
    """The model in an application's header (docs/update.md), or None"""
    name = image[0x250:0x260].split(b"\0")[0]
    return name.decode() if name and all(33 <= c < 127 for c in name) else None


async def device_info(link):
    """The running firmware's device info (frame 03), or None"""
    for _ in range(3):
        link.rx.clear()
        await link.write(jk_command(0x97))
        end = time.monotonic() + 1.5
        while time.monotonic() < end:
            i = link.rx.find(b"\x55\xaa\xeb\x90\x03")
            if i >= 0 and len(link.rx) >= i + 300:
                f = bytes(link.rx[i:i + 300])
                if sum(f[:-1]) & 0xff == f[-1]:
                    return f
                del link.rx[:i + 4]     # damaged: look further
                continue
            await link.wait_rx(end - time.monotonic())
    return None


async def board_model(link):
    """The model in the running firmware's device info, or None"""
    f = await device_info(link)
    return f and (f[6:22].split(b"\0")[0].decode("ascii", "replace") or None)


async def check_not_stock(link, args):
    """--xmodem goes only to a board known to run this firmware already
    (its marker in the device info), or with --over-stock"""
    if args.over_stock:
        return
    f = await device_info(link)
    if f is None or f[206:214] != b"JKCUSTOM":
        sys.exit("STOP: " + ("the board doesn't say what it runs" if f is None else
                             "the board runs the stock firmware") +
                 ". Flashing over the stock bootloader is not supported and can leave a board "
                 "only SWD repairs (docs/update.md). Nothing was written")


async def check_model(link, image, args):
    if args.force:
        return
    want = None if args.bootloader else image_model(image)
    # A bootloader waiting already doesn't know 0x97
    waiting = await link.request(HELLO, timeout=0.5, tries=1)
    got = None if waiting else await board_model(link)
    if want and got:
        if want.upper().replace("_", "-") != got.upper().replace("_", "-"):
            sys.exit(f"STOP: the board is a {got}, the image is for {want}. Nothing was written "
                     "(--force: flash it anyway)")
        print(f"the board is a {got}, as the image")
    else:
        print("NOTE: " + ("the image doesn't name its model" if not want else
                          f"the board can't tell its model now: make sure it is a {want}"))


class Hello:
    def __init__(self, info):
        self.version, self.app, self.app_max, self.page, self.valid = struct.unpack_from("<BIIHB", info)
        # v3: the CRC32 of the bootloader's 8 KB; v4: why it stays
        self.boot_crc = struct.unpack_from("<I", info, 12)[0] if len(info) >= 16 else None
        self.why = info[16] if len(info) >= 17 else None

    def __str__(self):
        crc = f", bootloader CRC32 {self.boot_crc:08x}" if self.boot_crc is not None else ""
        why = {0: "asked", 1: "no application", 2: "rescue: starts that failed",
               3: "button"}.get(self.why, self.why)
        why = f"; there because: {why}" if self.why is not None else ""
        return (f"bootloader v{self.version}: application at {self.app:08x}, up to {self.app_max} bytes, "
                f"{'valid' if self.valid else 'no valid'} application now{crc}{why}")


async def enter(link):
    """The bootloader's HELLO: already waiting, or after asking the firmware"""
    hello = await link.request(HELLO, timeout=1.0, tries=1)
    if hello is None:
        print("asking the firmware for the bootloader (0xFF)")
        # Again each time: one sent while the firmware still starts is lost
        for _ in range(4):
            await link.write(jk_command(0xff))
            await asyncio.sleep(1.5)
            hello = await link.request(HELLO, timeout=1.5, tries=1)
            if hello:
                break
    if hello is None and x_control(link, strict=True) == XNAK:
        sys.exit("the stock bootloader answers (XMODEM NAKs): use --xmodem")
    h = Hello(check(hello, "bootloader"))
    print(h)
    return h


async def wait_bootloader(link, client, deadline):
    """HELLO until a bootloader answers; 0xFF to the firmware every 10 s"""
    asked = 0
    while time.monotonic() < deadline:
        if not client.is_connected:
            raise BleakError("disconnected")
        if await link.request(HELLO, timeout=1.0, tries=1):
            return
        if time.monotonic() - asked > 10:
            asked = time.monotonic()
            await link.write(jk_command(0xff))
    sys.exit("no bootloader answered")


async def send(link, image, window):
    """WRITE frames for the whole image, window of them in flight"""
    start = time.monotonic()
    todo = list(range(0, len(image), DATA_CHUNK))
    pending = {}        # offset -> (sent at, tries)
    done = resent = 0
    by_offset = window > 1      # bootloader v2: each reply names its frame
    link.rx.clear()
    while todo or pending:
        while todo and len(pending) < window:
            off = todo.pop(0)
            await link.write(frame(WRITE, struct.pack("<I", off) + image[off:off + DATA_CHUNK]))
            pending[off] = (time.monotonic(), 1)
        await link.wait_rx(0.2)
        while (r := link.take_any()) is not None:
            cmd, status, data = r
            if cmd != WRITE:
                continue
            if by_offset:
                off = struct.unpack_from("<I", data)[0]
            else:
                off = next(iter(pending), None)
            if off not in pending:
                continue        # a late reply to a resent frame
            if status != 0:
                sys.exit(f"write at {off}: {STATUS.get(status, status)}")
            del pending[off]
            done += len(image[off:off + DATA_CHUNK])
        now = time.monotonic()
        for off, (at, tries) in list(pending.items()):
            if now - at > RESEND_S:
                # A frame lost: some Bluetooth modules (JK_B1A8S10P's) drop
                # a burst of several. One at a time from here on
                if window > 1:
                    window = 1
                    print("\n  frames lost: one at a time from now on (-w 1 skips the try)")
                if tries >= 5:
                    sys.exit(f"write at {off}: no reply")
                await link.write(frame(WRITE, struct.pack("<I", off) + image[off:off + DATA_CHUNK]))
                pending[off] = (time.monotonic(), tries + 1)
                resent += 1
        rate = done / max(time.monotonic() - start, 0.001)
        print(f"\r  {done * 100 // len(image):3d} %  {done}/{len(image)}  {rate / 1024:.1f} KB/s"
              f"  resent {resent}", end="", flush=True)
    print()


async def update_app(link, image, crc):
    h = await enter(link)
    if len(image) > h.app_max:
        sys.exit(f"image too big: {len(image)} > {h.app_max}")

    print("erasing")
    check(await link.request(ERASE, struct.pack("<I", len(image)), timeout=15), "erase")
    await send(link, image, WINDOW if h.version >= 2 else 1)

    print("checking")
    check(await link.request(FINISH, struct.pack("<II", len(image), crc), timeout=5), "finish")
    print("starting it")
    check(await link.request(BOOT, tries=1), "boot")
    print("done")


async def update_bootloader(link, image, crc, foreign=False):
    want = zlib.crc32(image.ljust(BOOT_SIZE, b"\xff"))
    h = await enter(link)
    if h.version < 3:
        sys.exit(f"bootloader v{h.version} can't update itself (v3 can): flash it over SWD once")
    if h.boot_crc == want:
        print("this bootloader is already installed")
        check(await link.request(BOOT, tries=1), "boot")
        return

    check(await link.request(SELF, struct.pack("<I", len(image))), "self")
    await send(link, image, WINDOW)
    print("checking (in the bootloader's RAM)")
    check(await link.request(FINISH, struct.pack("<II", len(image), crc), timeout=5), "finish")

    print("installing: don't power the board off")
    check(await link.request(INSTALL, tries=1), "install")
    if foreign:
        # Not this project's: no HELLO. Show what the new one sends (stock: its
        # banner, NAKs 0x15 while it waits for XMODEM)
        link.rx.clear()
        await asyncio.sleep(6.0)
        got = bytes(link.rx)
        text = "".join(chr(c) if 32 <= c < 127 else "." for c in got)
        print(f"after the reset, {len(got)} bytes: {text[:200]!r}")
        print(f"  NAKs (0x15): {got.count(0x15)}")
        print("done: the new bootloader is in place (not this project's, so not checked)")
        return
    await asyncio.sleep(2.0)    # write, reset, the application starts

    h = await enter(link)
    if h.boot_crc != want:
        sys.exit(f"the bootloader's CRC32 is {h.boot_crc:08x}, not {want:08x}: "
                 "don't reset the board, try again")
    print("installed; starting the application")
    check(await link.request(BOOT, tries=1), "boot")
    print("done")


async def main(args):
    image = open(args.image, "rb").read()
    if len(image) % 2:
        image += b"\xff"
    sp, reset = struct.unpack_from("<II", image)
    # RAM differs per MCU (firmware/mcu/*/chip.h: 20 KB, 32 KB): only a rough check here,
    # the bootloader checks the stack against its own MCU's RAM
    if args.bootloader:
        if not (0x20000000 < sp <= RAM_MAX and reset & 1 and BOOT_ADDR <= reset < BOOT_ADDR + len(image)):
            sys.exit(f"{args.image}: not a bootloader linked at 0x08000000 (sp {sp:08x}, reset {reset:08x})")
        if len(image) > BOOT_SIZE:
            sys.exit(f"{args.image}: {len(image)} bytes, the bootloader has {BOOT_SIZE}")
    elif not (0x20000000 < sp <= RAM_MAX and reset & 1 and 0x08002000 <= reset < 0x08020000):
        sys.exit(f"{args.image}: not linked at 0x08002000 (sp {sp:08x}, reset {reset:08x})")
    crc = zlib.crc32(image)
    print(f"{args.image}: {len(image)} bytes, CRC32 {crc:08x}")

    deadline = time.monotonic() + (args.wait or 0)
    while True:
        try:
            client = SerialClient(args.port) if args.port else BleakClient(args.address, timeout=15)
            async with client:
                link = Link(client)
                await client.start_notify(CHAR, link.feed)
                if args.xmodem:
                    await check_not_stock(link, args)
                await check_model(link, image, args)
                if args.xmodem:
                    await xmodem(link, image, args.wait)
                    return
                if args.wait:
                    print(f"waiting for the bootloader, up to {args.wait} s")
                    await wait_bootloader(link, client, deadline)
                if args.bootloader:
                    await update_bootloader(link, image, crc, args.foreign)
                else:
                    await update_app(link, image, crc)
                return
        except (BleakError, asyncio.TimeoutError, OSError) as e:
            if not args.wait or time.monotonic() > deadline:
                raise
            print(f"not connected ({e or type(e).__name__}); trying again")
            await asyncio.sleep(2)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    where = ap.add_mutually_exclusive_group(required=True)
    where.add_argument("-a", "--address", help="Bluetooth address of the BMS")
    where.add_argument("--port", metavar="DEV",
                       help="a serial device instead: the Bluetooth module's UART (QEMU's USART2 pty)")
    ap.add_argument("--bootloader", action="store_true",
                    help="the image is a bootloader (linked at 0x08000000): the bootloader rewrites itself")
    ap.add_argument("--foreign", action="store_true",
                    help="with --bootloader: not this project's (the stock one); not checked after the reset")
    ap.add_argument("-w", "--window", type=int, default=WINDOW,
                    help=f"WRITE frames in flight (default {WINDOW}; 1 for a slow Bluetooth module)")
    ap.add_argument("--wait", type=int, metavar="SECONDS",
                    help="keep connecting and asking until a bootloader answers (rescue window, button)")
    ap.add_argument("--xmodem", action="store_true",
                    help="for development, not supported: to a stock bootloader the board kept")
    ap.add_argument("--over-stock", action="store_true",
                    help="with --xmodem: also when the board isn't known to run this firmware. Not "
                    "supported, have an SWD probe at hand")
    ap.add_argument("--force", action="store_true",
                    help="flash also an image for another model than the board's")
    ap.add_argument("image", help="application image (.bin, linked at 0x08002000), or a bootloader's")
    args = ap.parse_args()
    if args.foreign and not args.bootloader:
        ap.error("--foreign goes with --bootloader")
    if args.over_stock and not args.xmodem:
        ap.error("--over-stock goes with --xmodem")
    if args.xmodem and args.bootloader:
        ap.error("--xmodem takes an application image")
    if not args.port and BleakClient is None:
        ap.error("Bluetooth needs bleak (pip install bleak), or use --port")
    WINDOW = max(1, args.window)
    asyncio.run(main(args))
