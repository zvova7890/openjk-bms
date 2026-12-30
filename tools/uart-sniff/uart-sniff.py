#!/usr/bin/env python3
"""
Find the BK3432 (Bluetooth) UART: flashes a sniffer that leaves every pin a
floating input and counts edges per pin. Measures twice, idle and while the
JK app is connected over Bluetooth: the pin that only toggles with the app
connected is the BK3432 TX -> MCU RX, the shortest pulse gives the baud.

    ./uart-sniff.py
    ./uart-sniff.py --no-flash --seconds 20
"""

import argparse
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ELF = os.path.join(HERE, "uart-sniff.elf")
sys.path.insert(0, os.path.dirname(HERE))
from bmp import ALL_PINS, Probe, pin_code  # noqa: E402

BAUDS = [1200, 2400, 4800, 9600, 14400, 19200, 38400, 57600, 115200,
         230400, 256000, 460800, 921600]


def measure(probe, seconds):
    probe.gdb("set var sniff_reset = 1")
    for left in range(seconds, 0, -1):
        print(f"\r  measuring, {left:2d} s left ", end="", flush=True)
        time.sleep(1)
    print("\r" + " " * 30 + "\r", end="")
    return probe.read_arrays("edges", "min_pulse", "levels", "sniff_cpu_hz", "sniff_loops")


def baud_guess(cycles, cpu_hz):
    if cycles == 0xFFFFFFFF or cycles == 0:
        return "", ""
    raw = cpu_hz / cycles
    std = min(BAUDS, key=lambda b: abs(b - raw) / b)
    # Bit time only means something when it's close to a standard rate
    near = std if abs(std - raw) / std < 0.1 else ""
    return f"{raw:.0f}", f"{near}"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", default="/dev/ttyACM0", help="BMP gdb port")
    ap.add_argument("--freq", default="100k", help="SWD frequency")
    ap.add_argument("--seconds", type=int, default=15, help="each measurement")
    ap.add_argument("--no-flash", action="store_true")
    a = ap.parse_args()

    probe = Probe(ELF, a.port, a.freq)

    if not a.no_flash:
        print("Building...")
        subprocess.run(["make", "-C", HERE, "-s"], check=True)
        print("Flashing...")
        probe.flash()
        time.sleep(0.5)

    print(f"\n1/2 Idle: keep the phone away from the BMS (app closed).")
    input("    Press Enter to start ")
    idle = measure(probe, a.seconds)

    print("\n2/2 Open the JK app and connect to the BMS (default PIN 123456).\n"
          "    If the BMS doesn't show up in the app, say so: the BK3432 may be\n"
          "    held in reset or unpowered by a pin this firmware doesn't drive.")
    input("    Press Enter once connected (or when the app is trying) ")
    act = measure(probe, a.seconds)

    cpu_hz = act["sniff_cpu_hz"][0]
    loops = act["sniff_loops"][0]
    # A pin edge can be timed no finer than one loop
    print(f"\nSample rate ~{loops / a.seconds / 1e6:.2f} MHz "
          f"({cpu_hz * a.seconds / max(loops, 1):.0f} cycles per sample)\n")

    print(f"{'pin':5s} {'level':>5s} {'idle':>8s} {'app':>8s} {'min us':>8s} {'~baud':>8s} {'std':>7s}")
    rows = []
    for name in ALL_PINS:
        i = pin_code(name)
        lvl = (act["levels"][i // 16] >> (i % 16)) & 1
        e0, e1 = idle["edges"][i], act["edges"][i]
        mp = act["min_pulse"][i]
        raw, std = baud_guess(mp, cpu_hz)
        us = f"{mp / cpu_hz * 1e6:.2f}" if mp != 0xFFFFFFFF else ""
        mark = "  <-- only with app" if e1 > 0 and e0 == 0 else ""
        rows.append(f"{name:5s} {lvl:5d} {e0:8d} {e1:8d} {us:>8s} {raw:>8s} {std:>7}{mark}")
    print("\n".join(rows))

    print("\nUART idles high (level 1). The other direction (MCU TX -> BK3432 RX)\n"
          "stays idle since the MCU doesn't answer; it's usually the pair of\n"
          "the found RX pin: PA10/PA9 USART1, PB7/PB6 USART1 remap,\n"
          "PA3/PA2 USART2, PB11/PB10 USART3.")


if __name__ == "__main__":
    main()
