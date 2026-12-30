#!/usr/bin/env python3
"""
Console to the BMS firmware over Bluetooth (the BK3432 passes text straight
through to the MCU UART). On connect it sends "log": the firmware prints its
log so far and then live log lines. Type commands at the "~> " prompt,
"help" lists them; lines arriving while you type go above it, what you've
typed stays. JK protocol frames in the stream are skipped (-v shows a
one-line note). Piped (tools/eeprom-save.py and the like): no prompt, the
text as it comes.

    ./ble-console.py                      # find the BMS by its FFE0 service
    ./ble-console.py -a AA:BB:CC:DD:EE:FF
    ./ble-console.py -n JK_BD4A8S4P
    ./ble-console.py -s /dev/pts/5         # a serial line instead: the
                                          # emulator (tools/qemu-board.py),
                                          # a USB-UART on the MCU's USART2
"""

import argparse
import asyncio
import os
import readline  # line editing and history for input()
import sys
import threading
import tty

SERVICE = "0000ffe0-0000-1000-8000-00805f9b34fb"
CHAR = "0000ffe1-0000-1000-8000-00805f9b34fb"
FRAME_HEADER = bytes([0x55, 0xAA, 0xEB, 0x90])
FRAME_LEN = 300
# Safe for the default 23 byte ATT MTU
CHUNK = 20
# Only in a terminal: piped, the output stays exactly the BMS's text
PROMPT = "~> " if sys.stdin.isatty() and sys.stdout.isatty() else ""
# A line without its end yet: shown after this long anyway (s)
PARTIAL_S = 0.3


class Stream:
    """Splits notifications into console text and JK frames."""

    def __init__(self, verbose):
        self.buf = bytearray()
        self.verbose = verbose
        self.partial = ""
        self.lock = threading.Lock()
        self.timer = None

    def feed(self, data):
        self.buf += data
        while True:
            i = self.buf.find(FRAME_HEADER)
            if i < 0:
                # Keep what could be the start of a header
                keep = 0
                for k in range(len(FRAME_HEADER) - 1, 0, -1):
                    if self.buf.endswith(FRAME_HEADER[:k]):
                        keep = k
                        break
                self.text(self.buf[:len(self.buf) - keep])
                del self.buf[:len(self.buf) - keep]
                return
            self.text(self.buf[:i])
            del self.buf[:i]
            if len(self.buf) < FRAME_LEN:
                return
            frame = bytes(self.buf[:FRAME_LEN])
            del self.buf[:FRAME_LEN]
            if self.verbose:
                ok = sum(frame[:-1]) & 0xFF == frame[-1]
                self.text(f"<JK frame type 0x{frame[4]:02x}{'' if ok else ', bad checksum'}>\n".encode())

    def text(self, data):
        if not data:
            return
        text = data.decode("utf-8", "replace").replace("\r", "")
        if not PROMPT:
            sys.stdout.write(text)
            sys.stdout.flush()
            return
        with self.lock:
            text = self.partial + text
            cut = text.rfind("\n") + 1
            self.partial = text[cut:]
            if cut:
                show(text[:cut])
            if self.timer:
                self.timer.cancel()
                self.timer = None
            if self.partial:
                self.timer = threading.Timer(PARTIAL_S, self.flush_partial)
                self.timer.daemon = True
                self.timer.start()

    def flush_partial(self):
        with self.lock:
            if self.partial:
                show(self.partial + "\n")
                self.partial = ""
            self.timer = None


def show(lines):
    """Lines above the prompt: clear the prompt line, print, draw it again
    with what's typed so far"""
    sys.stdout.write("\r\x1b[K" + lines + PROMPT + readline.get_line_buffer())
    sys.stdout.flush()


async def find(args):
    from bleak import BleakScanner
    if args.address:
        return args.address
    print("Scanning..." if not args.name else f"Scanning for {args.name}...")
    found = await BleakScanner.discover(timeout=args.scan, return_adv=True)
    hits = []
    for dev, adv in found.values():
        if args.name:
            if adv.local_name == args.name or dev.name == args.name:
                hits.append((adv.rssi, dev, adv))
        elif SERVICE in [u.lower() for u in adv.service_uuids]:
            hits.append((adv.rssi, dev, adv))
    if not hits:
        sys.exit("No BMS found (another client connected? the BMS accepts one)")
    hits.sort(key=lambda h: h[0], reverse=True)
    for rssi, dev, adv in hits:
        print(f"  {dev.address}  {adv.local_name or dev.name or '?'}  rssi {rssi}")
    return hits[0][1]


async def send(client, text):
    data = (text + "\r\n").encode()
    for i in range(0, len(data), CHUNK):
        await client.write_gatt_char(CHAR, data[i:i + CHUNK], response=False)


class SerialLink:
    """A tty (raw) in place of the Bluetooth link: the same text both ways"""

    def __init__(self, path, stream, done):
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        tty.setraw(self.fd)
        self.address = path
        loop = asyncio.get_running_loop()

        def readable():
            try:
                data = os.read(self.fd, 4096)
            except BlockingIOError:
                return
            except OSError:
                data = b""
            if not data:            # the other end closed
                loop.remove_reader(self.fd)
                print(("\r\x1b[K" if PROMPT else "\n") + "-- closed")
                done.set()
                return
            stream.feed(data)
        loop.add_reader(self.fd, readable)

    async def send(self, text):
        data = (text + "\r\n").encode()
        while data:
            try:
                n = os.write(self.fd, data)
            except BlockingIOError:
                await asyncio.sleep(0.01)
                continue
            data = data[n:]


def read_line():
    """input() with line editing; None on Ctrl-D"""
    try:
        return input(PROMPT)
    except EOFError:
        return None


async def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-a", "--address", help="Bluetooth address")
    ap.add_argument("-n", "--name", help="advertised name")
    ap.add_argument("--scan", type=float, default=8, help="scan seconds")
    ap.add_argument("-s", "--serial", help="a serial line (tty, pty) instead of Bluetooth")
    ap.add_argument("-v", "--verbose", action="store_true", help="note skipped JK frames")
    args = ap.parse_args()

    stream = Stream(args.verbose)
    done = asyncio.Event()
    if args.serial:
        link = SerialLink(args.serial, stream, done)
        print(f"-- on {args.serial}, Ctrl-D or Ctrl-C to quit\n")
        await link.send("log")
        await console(link.send, done)
        return

    from bleak import BleakClient
    target = await find(args)

    def disconnected(_):
        # Over the prompt line, if there's one
        print(("\r\x1b[K" if PROMPT else "\n") + "-- disconnected")
        done.set()

    async with BleakClient(target, disconnected_callback=disconnected) as client:
        print(f"-- connected to {client.address}, Ctrl-D or Ctrl-C to quit\n")
        await client.start_notify(CHAR, lambda _, data: stream.feed(data))
        await send(client, "log")
        await console(lambda text: send(client, text), done)


async def console(send_line, done):
    """Typed lines out until Ctrl-D or the link goes"""
    loop = asyncio.get_running_loop()
    while not done.is_set():
        reader = loop.run_in_executor(None, read_line)
        waiter = asyncio.ensure_future(done.wait())
        finished, _ = await asyncio.wait({reader, waiter}, return_when=asyncio.FIRST_COMPLETED)
        if waiter in finished:
            break
        waiter.cancel()
        line = reader.result()
        if line is None:        # Ctrl-D
            break
        await send_line(line)


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        print()
    # The stdin reader thread may still block in readline
    sys.stdout.flush()
    import os
    os._exit(0)
