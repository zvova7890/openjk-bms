#!/usr/bin/env python3
"""
Find the buzzer pin: builds and flashes the probe firmware over a Black Magic
Probe, then plays a tone on one MCU pin at a time and asks if you heard it.

    ./buzzer-probe.py                 # all pins
    ./buzzer-probe.py --pins PB5,PA8  # recheck some
    ./buzzer-probe.py --no-flash      # probe firmware already running
"""

import argparse
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ELF = os.path.join(HERE, "buzzer-probe.elf")

sys.path.insert(0, os.path.dirname(HERE))
from bmp import ALL_PINS, Probe, pin_code  # noqa: E402

NONE = 0xFF


def select(probe, code, hz):
    probe.gdb(f"set var probe_hz = {hz}", f"set var probe_pin = {code}")


def ask(name):
    while True:
        a = input(f"{name:5s} playing. Heard anything? [y/N/b(ack)/q] ").strip().lower()
        if a in ("", "n", "y", "b", "q"):
            return a or "n"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", default="/dev/ttyACM0", help="BMP gdb port")
    ap.add_argument("--freq", default="100k", help="SWD frequency")
    ap.add_argument("--hz", type=int, default=2700, help="tone frequency")
    ap.add_argument("--pins", help="comma separated, e.g. PB5,PA8")
    ap.add_argument("--no-flash", action="store_true")
    a = ap.parse_args()

    pins = ALL_PINS
    if a.pins:
        pins = [p.strip().upper() for p in a.pins.split(",")]
        unknown = [p for p in pins if p not in ALL_PINS]
        if unknown:
            sys.exit(f"Not probed (unknown, SWD or crystal): {', '.join(unknown)}")

    probe = Probe(ELF, a.port, a.freq)

    if not a.no_flash:
        print("Building...")
        subprocess.run(["make", "-C", HERE, "-s"], check=True)
        print("Flashing...")
        probe.flash()

    print(f"{len(pins)} pins, tone {a.hz} Hz, 200 ms on / 200 ms off.\n"
          "Only the selected pin is driven, the rest float like after reset.\n")

    heard = []
    i = 0
    try:
        while i < len(pins):
            name = pins[i]
            select(probe, pin_code(name), a.hz)
            r = ask(name)
            if r == "q":
                break
            if r == "b":
                i = max(0, i - 1)
                if pins[i] in heard:
                    heard.remove(pins[i])
                continue
            if r == "y":
                heard.append(name)
            i += 1
    except KeyboardInterrupt:
        print()
    finally:
        try:
            select(probe, NONE, a.hz)
            print("Tone off.")
        except Exception as e:
            print(f"Could not switch the tone off: {e}")

    print("\nHeard on: " + (", ".join(heard) if heard else "nothing"))
    if len(heard) == 1:
        p = heard[0]
        print(f"\n    make -C firmware clean && make -C firmware BUZZER_PORT={p[1]} BUZZER_PIN={p[2:]}")


if __name__ == "__main__":
    main()
