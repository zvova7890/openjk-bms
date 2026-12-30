#!/usr/bin/env python3
"""Exercise the balancer in QEMU: high cells, watch the shuttle.

Boots a whole-flash image on the jk-bd4a8s4p machine with the stock EEPROM
(balancer switch on, start-balance voltage 3700, trigger 10, current limit
400) and cells spread above the start voltage. The firmware's SampleBalance
task picks the highest and the lowest good cell, checks the conditions and
runs the draw side: TIM3_CH2 on the highest cell, SR_BALANCE, the current
regulated on PA6 against setting 18. The board integrates the shuttle on every
PA5 / PA6 read, so the capacitor voltage (bal-cap-mv, idle 700) climbs and the
charge drawn from the highest cell shows up in its bal-uas.

With cells all at the 3300 default the conditions never hold (the highest cell
is under the 3700 start voltage) and nothing moves; with the spread above, the
draw runs. The capacitor and the per-cell charge are read back through the
monitor and check the cap climbed and the highest cell lost charge.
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
                    help="seconds to let the balancer run (default 14)")
    args = ap.parse_args()

    tmp = tempfile.mkdtemp(prefix="jk-balance-")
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
    # count (setting 27): the highest cell the draw source, the lowest the push
    # target, the rest in between. The capacitor starts at its 700 mV idle.
    cells = {0: 3700, 3: 3900}
    for n in range(8):
        m.set(f"cell{n}", cells.get(n, 3800))
    m.set("short-ok", "true")
    m.set("charge-ok", "true")
    m.set("load-ma", 0)
    cap0 = m.get("bal-cap-mv")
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

    # let the SampleBalance task pick, meet the conditions and run draw slices
    deadline = time.time() + args.run_s
    cap = cap0
    uas = {n: 0 for n in range(8)}
    while time.time() < deadline:
        time.sleep(1.0)
        cap = m.get("bal-cap-mv")
        uas = {n: m.get(f"bal-uas{n}") for n in range(8)}

    drawn = min(uas.values())          # most-negative: the cell the draw took from
    pushed = max(uas.values())         # most-positive: the cell a push charged
    cap_up = cap - cap0
    ok = cap > cap0 and drawn < 0

    print(f"capacitor: {cap0} -> {cap} mV (+{cap_up})")
    print("charge moved (uAs): " + " ".join(f"c{n}={uas[n]}" for n in range(8)))
    print(f"drawn from cell {min(uas, key=uas.get)} ({drawn} uAs), "
          f"pushed into cell {max(uas, key=uas.get)} ({pushed} uAs)")
    print(f"[{'ok' if ok else 'FAIL'}] capacitor charged and a cell gave up charge")

    p.terminate()
    try:
        p.wait(timeout=2)
    except subprocess.TimeoutExpired:
        p.kill()
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()