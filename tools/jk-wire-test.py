#!/usr/bin/env python3
"""Exercise the wire-resistance scan in QEMU: a faulty wire stops the balancer.

The firmware's wire scan (FUN_0800bc70 / FUN_0800bb9e / FUN_0800baee) measures
each cell's sense-wire resistance by Ohm's law — it draws a balance current
through the cell and reads the cell's voltage sag on PA5. A wire whose measured
resistance falls outside [5, 4000] sets a fault bit, and the balancer's
conditions gate on the whole mask being zero.

The QEMU board models the sag: while the balancer draws from a cell, its tap
voltage drops by real_ma(bal_mv) * wire_mohm[n] / 1000. With a normal wire
(150 mohm) the measured resistance is in range and the balancer runs (the
healthy case, checked by jk-balance-test.py). This sets a very high wire
resistance on the draw-source cell so its measured resistance blows past 4000,
the fault bit sets, and the balancer must NOT run — the capacitor stays at its
idle voltage and no cell gives up charge.
"""
import argparse
import os
import socket
import subprocess
import sys
import tempfile
import time

FLASH_SIZE = 128 * 1024


def find_qemu(arg):
    from shutil import which
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    local = os.path.join(root, "qemu/src/qemu-11.1.4/build-f103/qemu-system-arm")
    for c in (arg, os.environ.get("QEMU"),
              local if os.path.exists(local) else None,
              which("qemu-system-arm")):
        if c:
            return c
    sys.exit("no qemu-system-arm with the jk-bd4a8s4p machine; --qemu or QEMU=")


def make_flash(path, image):
    flash = bytearray(b"\xff" * FLASH_SIZE)
    with open(image, "rb") as f:
        data = f.read()
    flash[:len(data)] = data
    with open(path, "wb") as f:
        f.write(flash)


class Monitor:
    def __init__(self, path):
        self.path = path

    def cmd(self, command, timeout=0.5):
        s = socket.socket(socket.AF_UNIX)
        s.connect(self.path)
        s.settimeout(timeout)
        out = b""
        s.sendall(command.encode() + b"\n")
        try:
            while True:
                d = s.recv(4096)
                if not d:
                    break
                out += d
        except socket.timeout:
            pass
        s.close()
        return out.decode(errors="replace")

    def set(self, prop, value):
        out = self.cmd(f"qom-set /machine/board {prop} {value}")
        if "rror" in out or "not found" in out:
            raise RuntimeError(f"qom-set {prop} {value}: {out.strip()}")

    def get(self, prop):
        out = self.cmd(f"qom-get /machine/board {prop}")
        for tok in out.replace("(qemu)", " ").split():
            try:
                return int(tok)
            except ValueError:
                continue
        raise RuntimeError(f"qom-get {prop}: no value in {out!r}")


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--image", required=True, help="the whole-flash image")
    ap.add_argument("--eeprom", required=True, help="the stock EEPROM image")
    ap.add_argument("--qemu", help="the qemu-system-arm binary")
    ap.add_argument("--run-s", type=float, default=14.0,
                    help="seconds to let the firmware run (default 14)")
    args = ap.parse_args()

    tmp = tempfile.mkdtemp(prefix="jk-wire-")
    flash = os.path.join(tmp, "flash.bin")
    sock = os.path.join(tmp, "usart2.sock")
    mon = os.path.join(tmp, "mon.sock")
    make_flash(flash, args.image)

    cmd = [find_qemu(args.qemu), "-M", "jk-bd4a8s4p", "-nographic",
           "-monitor", f"unix:{mon},server,nowait",
           "-serial", f"unix:{sock},server,nowait",
           "-serial", "null", "-serial", "null",
           "-global", f"stm32f1-flash.file={flash}",
           "-global", f"gpio-i2c-eeprom.file={os.path.abspath(args.eeprom)}",
           "-S", "-icount", "shift=auto"]
    p = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)

    for _ in range(100):
        if os.path.exists(mon):
            break
        time.sleep(0.05)
    m = Monitor(mon)

    # A spread above the 3700 start-balance voltage, within the connected-cell
    # count (setting 27). Cell 3 is the highest (the draw source) and gets a
    # very high wire resistance, so its measured resistance blows past 4000 and
    # the wire-fault mask gates the balancer off.
    cells = {0: 3700, 3: 3900}
    for n in range(8):
        m.set(f"cell{n}", cells.get(n, 3800))
    m.set("wire-mohm3", 100000)   # 100 ohm: a broken / high-resistance wire
    m.set("short-ok", "true")
    m.set("charge-ok", "true")
    m.set("load-ma", 0)
    cap0 = m.get("bal-cap-mv")
    m.cmd("cont")

    deadline = time.time() + args.run_s
    cap = cap0
    uas = {n: 0 for n in range(8)}
    while time.time() < deadline:
        time.sleep(1.0)
        cap = m.get("bal-cap-mv")
        uas = {n: m.get(f"bal-uas{n}") for n in range(8)}

    moved = any(v != 0 for v in uas.values())
    cap_up = cap - cap0
    # The faulty wire must stop the balancer: the cap stays put and no cell
    # gives up charge. (NOTE: this signal is only clean once the settings
    # EEPROM read is fixed — until then cells_count() falls back to 8 and the
    # scan / balancer run on the wrong cell count; see the README.)
    ok = (not moved) and cap == cap0

    print(f"capacitor: {cap0} -> {cap} mV (+{cap_up})")
    print("charge moved (uAs): " + " ".join(f"c{n}={uas[n]}" for n in range(8)))
    print(f"[{'ok' if ok else 'FAIL'}] faulty wire stopped the balancer "
          f"(cap held, no charge moved)")

    p.terminate()
    try:
        p.wait(timeout=2)
    except subprocess.TimeoutExpired:
        p.kill()
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()