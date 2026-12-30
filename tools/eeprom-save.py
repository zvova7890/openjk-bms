#!/usr/bin/env python3
"""
Saves the BMS EEPROM to a file: runs the firmware's "eeprom" console command
over Bluetooth and collects its "EE <offset> <hex>" lines.

    ./eeprom-save.py eeprom.bin                 # find the BMS by its service
    ./eeprom-save.py eeprom.bin -a AA:BB:CC:DD:EE:FF

Also works on a saved console log: ./eeprom-save.py eeprom.bin --from log.txt
"""

import argparse
import re
import subprocess
import sys
import threading
import time
from pathlib import Path

LINE = re.compile(r"^EE ([0-9a-f]{4}) ([0-9a-f]{64})\s*$")
CONSOLE = Path(__file__).resolve().parent / "ble-console" / "ble-console.py"


def parse(text):
    data = {}
    for line in text.splitlines():
        m = LINE.match(line.strip())
        if m:
            data[int(m.group(1), 16)] = bytes.fromhex(m.group(2))
    return data


def capture(args):
    cmd = [sys.executable, str(CONSOLE)]
    if args.address:
        cmd += ["-a", args.address]
    p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, text=True)

    def send_later():
        time.sleep(3)           # let the log replay finish first
        p.stdin.write("eeprom\n")
        p.stdin.flush()

    out = []
    for line in p.stdout:
        out.append(line)
        if line.startswith("-- connected"):
            threading.Thread(target=send_later, daemon=True).start()
        # "EE end", not the log's "eeprom: dumped": the console replays the
        # log first, with earlier dumps' lines in it
        if line.strip() == "EE end" or line.startswith("-- disconnected"):
            break
    # Ctrl-D: the console disconnects cleanly (killing it can leave BlueZ
    # holding the link, and the BMS accepts only one client)
    p.stdin.close()
    try:
        p.wait(timeout=10)
    except subprocess.TimeoutExpired:
        p.terminate()
    return "".join(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("output", type=Path)
    ap.add_argument("-a", "--address", help="Bluetooth address")
    ap.add_argument("--from", dest="source", type=Path, help="parse a saved console log instead")
    args = ap.parse_args()

    text = args.source.read_text() if args.source else capture(args)
    data = parse(text)
    if not data:
        sys.exit("no EE lines received")

    size = max(data) + 32
    missing = [o for o in range(0, size, 32) if o not in data]
    image = b"".join(data.get(o, b"\xff" * 32) for o in range(0, size, 32))
    args.output.write_bytes(image)
    print(f"{args.output}: {len(image)} bytes")
    if missing:
        print(f"warning: {len(missing)} lines missing (filled with ff): "
              + " ".join(f"{o:04x}" for o in missing[:16]))
    for line in text.splitlines():
        if line.startswith("block 0x") or "no answer" in line:
            print(" ", line.strip())


if __name__ == "__main__":
    main()
