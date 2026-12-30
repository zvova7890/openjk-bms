#!/usr/bin/env python3
"""
Capture what the BK3432 (Bluetooth) sends to the MCU: USART2 RX on PA3,
receive only. Connect with the JK app while it measures; the bytes are
printed as frames split on gaps.

    ./uart-capture.py
    ./uart-capture.py --baud 9600 --no-flash
"""

import argparse
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ELF = os.path.join(HERE, "uart-capture.elf")
sys.path.insert(0, os.path.dirname(HERE))
from bmp import Probe  # noqa: E402

CAP_SIZE = 1024


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", default="/dev/ttyACM0", help="BMP gdb port")
    ap.add_argument("--freq", default="100k", help="SWD frequency")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--seconds", type=int, default=10)
    ap.add_argument("--gap-ms", type=float, default=2.0, help="silence that splits frames")
    ap.add_argument("--no-flash", action="store_true")
    a = ap.parse_args()

    probe = Probe(ELF, a.port, a.freq)

    if not a.no_flash:
        print("Building...")
        subprocess.run(["make", "-C", HERE, "-s"], check=True)
        print("Flashing...")
        probe.flash()
        time.sleep(0.5)

    print(f"USART2 RX (PA3) at {a.baud} baud, receive only.")
    input("Press Enter, then connect with the JK app within a few seconds ")
    probe.gdb(f"set var cap_baud = {a.baud}", "set var cap_reset = 1")
    for left in range(a.seconds, 0, -1):
        print(f"\r  capturing, {left:2d} s left ", end="", flush=True)
        time.sleep(1)
    print("\r" + " " * 30 + "\r", end="")

    st = probe.read_arrays("cap_count", "cap_framing_errors", "cap_noise_errors",
                           "cap_overruns", "cap_cpu_hz")
    n = st["cap_count"][0]
    cpu_hz = st["cap_cpu_hz"][0]
    print(f"{n} bytes, framing errors {st['cap_framing_errors'][0]}, "
          f"noise {st['cap_noise_errors'][0]}, overruns {st['cap_overruns'][0]}"
          + (" (buffer full)" if n >= CAP_SIZE else ""))
    if not n:
        print("Nothing received. Was the app connected and polling?")
        return
    if st["cap_framing_errors"][0] > n // 10:
        print("Many framing errors: probably the wrong baud, try --baud")

    d = probe.read_arrays(f"cap_data[0]@{n}", f"cap_time[0]@{n}")
    data, times = d[f"cap_data[0]@{n}"], d[f"cap_time[0]@{n}"]

    # Split into frames on gaps, timestamps wrap at 2^32 cycles (~67 s)
    frames = []
    t0 = times[0]
    for b, t in zip(data, times):
        ms = ((t - t0) & 0xFFFFFFFF) / cpu_hz * 1000
        if not frames or ms - frames[-1][1] > a.gap_ms:
            frames.append([ms, ms, []])
        frames[-1][1] = ms
        frames[-1][2].append(b)

    print(f"\n{len(frames)} frames:")
    for start, _, fb in frames:
        print(f"{start:9.1f} ms  {len(fb):4d} B  {bytes(fb).hex(' ')}")


if __name__ == "__main__":
    main()
