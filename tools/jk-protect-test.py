#!/usr/bin/env python3
"""Exercise the protection in QEMU: drive the conditions, check the MOSFETs.

Boots a whole-flash image on the jk-bd4a8s4p machine, then changes the cell
voltages, the comparators and the load through the QEMU monitor and reads the
pack current (flow-ma) back. The board computes flow-ma as the load's current
where the matching MOSFET lets it through, so:

  load-ma = +1000 -> flow-ma = 1000  iff the charge MOSFET (PA12) is on
  load-ma = -1000 -> flow-ma = -1000 iff the discharge MOSFET (PB5) is on

Each case sets the conditions, waits for the firmware to sample and update,
reads the two MOSFET states, and compares with what the protection should do
(docs/hardware.md: a cell over OVP or a charge over-current drops the charge
MOSFET; a cell under UVP or a short drops the discharge MOSFET).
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
        # the monitor wraps the value in "(qemu) " prompts; take the first
        # integer token (the value)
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
    ap.add_argument("--qemu", help="the qemu-system-arm binary")
    ap.add_argument("--eeprom", help="the board's EEPROM image (for the settings)")
    ap.add_argument("--boot-wait", type=float, default=1.0)
    args = ap.parse_args()

    tmp = tempfile.mkdtemp(prefix="jk-protect-")
    flash = os.path.join(tmp, "flash.bin")
    sock = os.path.join(tmp, "usart2.sock")
    mon = os.path.join(tmp, "mon.sock")
    make_flash(flash, args.image)

    cmd = [find_qemu(args.qemu), "-M", "jk-bd4a8s4p", "-nographic",
           "-monitor", f"unix:{mon},server,nowait",
           "-serial", f"unix:{sock},server,nowait",
           "-serial", "null", "-serial", "null",
           "-global", f"stm32f1-flash.file={flash}",
           "-S", "-icount", "shift=auto"]
    if args.eeprom:
        cmd += ["-global", f"gpio-i2c-eeprom.file={os.path.abspath(args.eeprom)}"]
    p = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)

    for _ in range(100):
        if os.path.exists(mon):
            break
        time.sleep(0.05)
    m = Monitor(mon)
    # normal cells, comparators ok, no load; then run
    for n in range(8):
        m.set(f"cell{n}", 3300)
    m.set("short-ok", "true")
    m.set("charge-ok", "true")
    m.set("load-ma", 0)
    m.cmd("cont")

    # connect to USART2 only so the socket exists (it is not read)
    for _ in range(100):
        if os.path.exists(sock):
            try:
                s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                s.connect(sock)
                s.close()
            except OSError:
                pass
            break
        time.sleep(0.05)
    time.sleep(args.boot_wait)

    def mosfet_state():
        """(charge_on, discharge_on) from the pack current."""
        m.set("load-ma", 1000)
        charge_on = m.get("flow-ma") == 1000
        m.set("load-ma", -1000)
        discharge_on = m.get("flow-ma") == -1000
        m.set("load-ma", 0)
        return charge_on, discharge_on

    def settle(cell_overrides=None, short_ok=None, charge_ok=None, wait=0.8):
        for n in range(8):
            m.set(f"cell{n}", (cell_overrides or {}).get(n, 3300))
        if short_ok is not None:
            m.set("short-ok", "true" if short_ok else "false")
        if charge_ok is not None:
            m.set("charge-ok", "true" if charge_ok else "false")
        time.sleep(wait)

    cases = [
        # (name, settle kwargs, expected (charge_on, discharge_on))
        ("normal: cells in range, switches on, comparators ok",
         {}, (True, True)),
        ("cell 0 under UVP (2000 < 2820): discharge off, charge on",
         {"cell_overrides": {0: 2000}}, (True, False)),
        ("cell 0 over OVP (4300 > 4200): charge off, discharge on",
         {"cell_overrides": {0: 4300}}, (False, True)),
        ("short circuit (SCP comparator tripped): discharge off",
         {"short_ok": False}, (True, False)),
        ("charge over-current (comparator tripped): charge off",
         {"short_ok": True, "charge_ok": False}, (False, True)),
    ]

    failures = 0
    for name, kwargs, expected in cases:
        settle(**kwargs)
        charge_on, discharge_on = mosfet_state()
        ok = (charge_on, discharge_on) == expected
        if not ok:
            failures += 1
        print(f"[{'ok' if ok else 'FAIL'}] {name}")
        print(f"       charge={'on' if charge_on else 'off'} "
              f"discharge={'on' if discharge_on else 'off'} "
              f"(expected charge={'on' if expected[0] else 'off'} "
              f"discharge={'on' if expected[1] else 'off'})")

    p.terminate()
    try:
        p.wait(timeout=2)
    except subprocess.TimeoutExpired:
        p.kill()
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()