#!/usr/bin/env python3
"""
Saves what a BMS says about itself, over Bluetooth: name, serial number,
passwords, dates, user data, settings, cycles and SOC. Works with the stock
firmware, so run it BEFORE flashing anything (docs/update.md, "Before
replacing the stock firmware"). Close the JK app first: the BMS takes one
connection at a time.

    ./jk-info-save.py -a <address>             # -> jk-info-<serial>-<date>.json, .jkcfg
    ./jk-info-save.py                          # looks for the BMS
    ./jk-info-save.py -a <address> -o my-bms   # -> my-bms.json, my-bms.jkcfg
    ./jk-info-save.py --port /dev/pts/N        # the module's UART, or QEMU's

It only asks: 0x97 (device info) and 0x96 (settings, cell info). Nothing is
written to the BMS. (0x9b, 0x9c, 0x9f, 0xa0, 0xa2 are the commands that SET
the name, passwords and user data.)

.json: the fields, and the three frames as they came, in hex.
.jkcfg: the settings and device info frames, as the JK app exports them.

Both hold the BMS's passwords: keep them private.
"""

import argparse
import asyncio
import importlib.util
import json
import os
import re
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("ble_update", os.path.join(HERE, "ble-update.py"))
ble = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ble)

SERVICE = "0000ffe0-0000-1000-8000-00805f9b34fb"
HEAD = b"\x55\xaa\xeb\x90"
FRAME = 300
SETTINGS, CELLS, INFO = 0x01, 0x02, 0x03
WORDS = 70			# settings, u32 each, from byte 6


def take_frames(rx, frames):
    """Moves the complete, valid frames out of rx into frames[type]"""
    while True:
        i = rx.find(HEAD)
        if i < 0:
            del rx[:max(0, len(rx) - 3)]
            return
        del rx[:i]
        if len(rx) < FRAME:
            return
        f = bytes(rx[:FRAME])
        if sum(f[:-1]) & 0xff != f[-1]:
            del rx[:4]		# damaged: look further
            continue
        frames[f[4]] = f
        del rx[:FRAME]


async def ask(link, code, want, frames, timeout=6.0, tries=3):
    """Sends a command until every wanted frame came"""
    for _ in range(tries):
        await link.write(ble.jk_command(code))
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            take_frames(link.rx, frames)
            if all(t in frames for t in want):
                return True
            await link.wait_rx(min(0.5, end - time.monotonic()))
    return False


def text(f, at, n):
    return f[at:at + n].split(b"\0")[0].decode("utf-8", "replace")


def decode(frames):
    f = frames[INFO]
    u32 = lambda d, at: struct.unpack_from("<I", d, at)[0]
    out = {"device": {
        "model": text(f, 6, 16),
        "hardware_version": text(f, 22, 8),
        "software_version": text(f, 30, 8),
        "run_time_s": u32(f, 38),
        "power_on_count": u32(f, 42),
        "name": text(f, 46, 16),
        "bluetooth_password": text(f, 62, 16),
        "first_on_date": text(f, 78, 8),
        "serial": text(f, 86, 16),
        "user_data": text(f, 102, 16),
        "settings_password": text(f, 118, 16),
        "user_data_2": text(f, 134, 16),
        "agency_id": f[182] | f[183] << 8,
        "custom_firmware": f[206:214] == b"JKCUSTOM",
    }}
    if CELLS in frames:
        c = frames[CELLS]
        out["state"] = {
            "soc_percent": c[173],
            "remaining_mah": u32(c, 174),
            "full_mah": u32(c, 178),
            "cycles": u32(c, 182),
            "discharged_total_mah": u32(c, 186),
        }
    if SETTINGS in frames:
        s = frames[SETTINGS]
        out["settings"] = {str(n): u32(s, 6 + n * 4) for n in range(WORDS)}
    out["frames"] = {f"{t:02x}": d.hex() for t, d in sorted(frames.items()) if t in (SETTINGS, CELLS, INFO)}
    return out


def save(path, data):
    """A new file, readable by its owner only: it has the passwords"""
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(fd, "wb") as f:
        f.write(data)
    print(f"saved {path}")


async def find():
    from bleak import BleakScanner
    print("looking for a BMS (10 s)...")
    found = await BleakScanner.discover(timeout=10, return_adv=True)
    bms = [(d.address, a.local_name or d.name or "?") for d, a in found.values()
           if SERVICE in [u.lower() for u in a.service_uuids]]
    if len(bms) == 1:
        print(f"found {bms[0][1]} at {bms[0][0]}")
        return bms[0][0]
    for address, name in bms:
        print(f"  {address}  {name}")
    sys.exit("several: choose one with -a" if bms else "none found: is the JK app still connected to it?")


async def main(args):
    if args.port:
        client = ble.SerialClient(args.port)
    else:
        if ble.BleakClient is None:
            sys.exit("needs bleak (pip install bleak)")
        client = ble.BleakClient(args.address or await find(), timeout=15)
    frames = {}
    async with client:
        link = ble.Link(client)
        await client.start_notify(ble.CHAR, link.feed)
        if not await ask(link, 0x97, [INFO], frames):
            sys.exit("no device info: nothing saved")
        rest = await ask(link, 0x96, [SETTINGS, CELLS], frames)

    out = decode(frames)
    d = out["device"]
    for k, v in d.items():
        print(f"  {k:20s} {v}")
    for k, v in out.get("state", {}).items():
        print(f"  {k:20s} {v}")
    if d["custom_firmware"]:
        print("NOTE: this BMS already runs the custom firmware: the version is that firmware's,\n"
              "and the cycles and SOC are the ones it counted")

    stamp = time.strftime("%Y%m%d-%H%M%S")
    base = args.out or "jk-info-" + "-".join(x for x in (re.sub(r"[^\w.]", "_", d["serial"]), stamp) if x)
    try:
        save(base + ".json", (json.dumps(out, indent=2, ensure_ascii=False) + "\n").encode())
        if SETTINGS in frames:
            save(base + ".jkcfg", frames[SETTINGS] + frames[INFO])
    except FileExistsError as e:
        sys.exit(f"{e.filename} exists: another name with -o")
    print("They hold the BMS's passwords: keep them private.")
    if not rest:
        sys.exit("INCOMPLETE: the settings or the cell info didn't come, run it again")


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    where = ap.add_mutually_exclusive_group()
    where.add_argument("-a", "--address", help="Bluetooth address of the BMS")
    where.add_argument("--port", metavar="DEV", help="a serial device instead (the module's UART, 115200)")
    ap.add_argument("-o", "--out", metavar="NAME", help="the files' name, without the ending")
    try:
        asyncio.run(main(ap.parse_args()))
    except (OSError, asyncio.TimeoutError, ble.BleakError) as e:
        sys.exit(f"connection failed: {e or type(e).__name__}")
