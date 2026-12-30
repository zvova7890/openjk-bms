#!/usr/bin/env python3
"""
Writes a saved EEPROM image (tools/eeprom-save.py) back to the BMS over
Bluetooth, through the firmware's console ("eeprom write", 16 bytes a line).

    ./eeprom-restore.py eeprom.bin -a AA:BB:CC:DD:EE:FF
    ./eeprom-restore.py eeprom.bin --dry-run      # only show what differs

1. Dumps the EEPROM as it is now into <image>.before-restore.bin (so a
   restore can be undone).
2. Writes only the 16-byte pieces that differ, each read back by the
   firmware.
3. Dumps again and compares.
4. Reboots the BMS, so everything reads its settings again (unless
   --no-reboot).

Only the EEPROM itself, 0x000..0x7ff: a dump also shows 0x800.. (other
addresses on the bus answering), never written.
"""

import argparse
import importlib.util
import queue
import re
import subprocess
import sys
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
CONSOLE = HERE / "ble-console" / "ble-console.py"
SIZE = 0x800
PIECE = 16
EW = re.compile(r"EW ([0-9a-f]{4}) (ok|fail.*)")

spec = importlib.util.spec_from_file_location("eeprom_save", HERE / "eeprom-save.py")
eeprom_save = importlib.util.module_from_spec(spec)
spec.loader.exec_module(eeprom_save)


class Console:
    """The Bluetooth console as a subprocess, its lines in a queue"""

    def __init__(self, address):
        cmd = [sys.executable, str(CONSOLE)]
        if address:
            cmd += ["-a", address]
        self.p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, text=True)
        self.lines = queue.Queue()
        threading.Thread(target=self._read, daemon=True).start()
        self.wait(lambda l: l.startswith("-- connected"), 60, "no connection")
        # Let the log replay finish first
        time.sleep(3)
        self.drain()

    def _read(self):
        for line in self.p.stdout:
            self.lines.put(line.rstrip("\r\n"))
        self.lines.put(None)

    def drain(self):
        while not self.lines.empty():
            self.lines.get_nowait()

    def send(self, text):
        self.p.stdin.write(text + "\n")
        self.p.stdin.flush()

    def wait(self, match, timeout, what):
        """Lines until match(line) is true; returns them all"""
        got = []
        end = time.time() + timeout
        while True:
            try:
                line = self.lines.get(timeout=max(0.1, end - time.time()))
            except queue.Empty:
                line = ""
            if line is None or line.startswith("-- disconnected"):
                sys.exit(f"console disconnected ({what})")
            if line:
                got.append(line)
                if match(line):
                    return got
            if time.time() > end:
                sys.exit(f"timeout: {what}")

    def dump(self):
        self.send("eeprom")
        # "EE end" (console output), not the log's "eeprom: dumped": the
        # log replay at connection holds earlier dumps' lines
        got = self.wait(lambda l: l.strip() == "EE end", 120, "eeprom dump")
        data = eeprom_save.parse("\n".join(got))
        image = b"".join(data.get(o, b"") for o in range(0, SIZE, 32))
        if len(image) != SIZE:
            sys.exit(f"dump incomplete: {len(image)} of {SIZE} bytes")
        return image

    def close(self):
        # Ctrl-D: the console disconnects cleanly (the BMS takes one client)
        self.p.stdin.close()
        try:
            self.p.wait(timeout=10)
        except subprocess.TimeoutExpired:
            self.p.terminate()


def pieces(old, new):
    return [o for o in range(0, SIZE, PIECE) if old[o:o + PIECE] != new[o:o + PIECE]]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", type=Path, help="a file from eeprom-save.py")
    ap.add_argument("-a", "--address", help="Bluetooth address")
    ap.add_argument("--dry-run", action="store_true", help="show what differs, write nothing")
    ap.add_argument("--no-reboot", action="store_true", help="don't reboot the BMS afterwards")
    args = ap.parse_args()

    want = args.image.read_bytes()
    if len(want) < SIZE:
        sys.exit(f"{args.image}: {len(want)} bytes, want at least {SIZE}")
    want = want[:SIZE]

    con = Console(args.address)
    try:
        now = con.dump()
        todo = pieces(now, want)
        print(f"{len(todo)} of {SIZE // PIECE} pieces differ")
        for o in todo:
            print(f"  {o:04x}  now {now[o:o + PIECE].hex()}")
            print(f"        want {want[o:o + PIECE].hex()}")
        if args.dry_run or not todo:
            return

        backup = args.image.with_name(args.image.stem + ".before-restore.bin")
        backup.write_bytes(now)
        print(f"as it was: {backup}")

        failed = []
        for n, o in enumerate(todo, 1):
            con.send(f"eeprom write {o:04x} {want[o:o + PIECE].hex()}")
            got = con.wait(lambda l: EW.search(l) and EW.search(l).group(1) == f"{o:04x}", 20,
                           f"write {o:04x}")
            result = EW.search(got[-1]).group(2)
            print(f"  [{n}/{len(todo)}] {o:04x} {result}")
            if result != "ok":
                failed.append(o)

        after = con.dump()
        left = pieces(after, want)
        if left or failed:
            print("not restored: " + " ".join(f"{o:04x}" for o in sorted(set(left) | set(failed))))
            sys.exit(1)
        print("restored, read back the same")

        if not args.no_reboot:
            con.send("reboot")
            time.sleep(1)
            print("BMS rebooting")
    finally:
        con.close()


if __name__ == "__main__":
    main()
