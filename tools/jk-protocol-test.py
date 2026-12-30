#!/usr/bin/env python3
"""Round-trip a JK command over USART2 in QEMU and check the reply.

Boots a whole-flash image on the jk-bd4a8s4p machine with USART2 on a unix
socket (no pty, so no boot-output race and binary bytes pass cleanly), waits
for the firmware to settle, sends a 20-byte command, and reads back the
acknowledgement and any info frames.

  tools/jk-protocol-test.py --image firmware/jk-bms-full.bin
  tools/jk-protocol-test.py --image ... --cmd 97          # device info
  tools/jk-protocol-test.py --image ... --cmd 96          # cell info
  tools/jk-protocol-test.py --image ... --cmd ff          # bootloader trigger

The command is given as a hex byte string (the code is byte 4; the checksum
is filled in). The reply is parsed into ACKs and frames.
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
    if len(data) > FLASH_SIZE:
        sys.exit(f"{image}: {len(data)} bytes, past the flash")
    flash[:len(data)] = data
    with open(path, "wb") as f:
        f.write(flash)


def checksum(frame):
    """The JK sum: the low 8 bits of the bytes before the sum byte."""
    return sum(frame[:-1]) & 0xFF


def monitor_cmd(path, command, timeout=0.5):
    """One QEMU monitor command, its output lines (qom-set / cont)."""
    s = socket.socket(socket.AF_UNIX)
    s.connect(path)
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


def parse_reply(buf, full=False):
    """Split a reply stream into ACKs (AA 55 90 EB C8 01) and frames
    (55 AA EB 90). Returns a list of (kind, detail)."""
    out = []
    i = 0
    n = len(buf)
    while i < n:
        if buf[i:i + 4] == b"\xaa\x55\x90\xeb":
            if i + 20 <= n and buf[i + 4:i + 6] == b"\xc8\x01":
                result = buf[i + 6]
                s = sum(buf[i:i + 19]) & 0xFF
                ok = "ok" if s == buf[i + 19] else f"BADSUM want {s:02x}"
                out.append(("ACK", f"result={result} {ok}"))
                i += 20
                continue
        if buf[i:i + 4] == b"\x55\xaa\xeb\x90":
            if i + 300 <= n:
                ftype = buf[i + 4]
                counter = buf[i + 5]
                s = sum(buf[i:i + 299]) & 0xFF
                ok = "ok" if s == buf[i + 299] else f"BADSUM want {s:02x}"
                payload = buf[i + 6:i + 298]
                shown = payload.hex() if full else payload[:32].hex()
                out.append(("FRAME", f"type={ftype:02x} counter={counter} {ok} "
                                     f"{'payload' if full else 'head'}={shown}"))
                i += 300
                continue
        i += 1
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--image", required=True, help="the whole-flash image")
    ap.add_argument("--cmd", default="97", help="the command code, hex (default 97); "
                                                "the checksum is filled in")
    ap.add_argument("--data", default="", help="hex data bytes to put in the command (up to 13)")
    ap.add_argument("--qemu", help="the qemu-system-arm binary")
    ap.add_argument("--boot-wait", type=float, default=1.5, help="seconds to let the firmware boot")
    ap.add_argument("--read-wait", type=float, default=1.5, help="seconds to read the reply")
    ap.add_argument("--cells", metavar="MV[,MV..]",
                    help="the board's cell voltages, mV (one value: all 8; "
                         "default: the board's 3300). Set before the firmware runs")
    ap.add_argument("--eeprom", metavar="FILE",
                    help="the board's EEPROM image (4 KB), read for frames 01/03")
    ap.add_argument("--dump-frames", action="store_true",
                    help="print each frame's full 292-byte payload (for diffing "
                         "against the EEPROM)")
    args = ap.parse_args()

    cells = None
    if args.cells:
        cells = [int(v) for v in args.cells.split(",")]
        cells = cells * 8 if len(cells) == 1 else cells
        if len(cells) != 8:
            sys.exit("--cells: one value or 8")

    code = int(args.cmd.replace(" ", ""), 16) & 0xFF
    data = bytes.fromhex(args.data.replace(" ", "")) if args.data else b""
    if len(data) > 13:
        sys.exit("--data: at most 13 bytes")
    # AA 55 90 EB <code> <len> <data 13> <sum>
    frame = bytearray(b"\xaa\x55\x90\xeb")
    frame.append(code)              # code
    frame.append(len(data))         # len
    frame += data
    frame += b"\x00" * (13 - len(data))
    frame.append(checksum(frame))
    assert len(frame) == 20, len(frame)

    tmp = tempfile.mkdtemp(prefix="jk-proto-")
    flash = os.path.join(tmp, "flash.bin")
    sock = os.path.join(tmp, "usart2.sock")
    mon = os.path.join(tmp, "mon.sock")
    make_flash(flash, args.image)

    qemu = find_qemu(args.qemu)
    cmd = [qemu, "-M", "jk-bd4a8s4p", "-nographic",
           "-monitor", f"unix:{mon},server,nowait",
           "-serial", "null",
           "-serial", f"unix:{sock},server,nowait",
           "-serial", "null",
           "-global", f"stm32f1-flash.file={flash}",
           "-icount", "shift=auto"]
    if args.eeprom:
        cmd += ["-global", f"gpio-i2c-eeprom.file={os.path.abspath(args.eeprom)}"]
    if cells:
        cmd.append("-S")             # stopped: set the cells, then continue
    p = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)

    s = None
    for _ in range(100):
        if os.path.exists(sock):
            try:
                s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                s.connect(sock)
                break
            except OSError:
                s.close()
                s = None
        time.sleep(0.05)
    if s is None:
        p.terminate()
        sys.exit("could not connect to the USART2 socket")

    if cells:
        # wait for the monitor, set the cells, then run
        for _ in range(100):
            if os.path.exists(mon):
                break
            time.sleep(0.05)
        for n, mv in enumerate(cells):
            out = monitor_cmd(mon, f"qom-set /machine/board cell{n} {mv}")
            if "rror" in out or "not found" in out:
                p.terminate()
                sys.exit(f"qom-set cell{n}: {out.strip()}")
        monitor_cmd(mon, "cont")

    s.settimeout(0.2)
    boot = b""
    t0 = time.time()
    while time.time() - t0 < args.boot_wait:
        try:
            d = s.recv(4096)
            if d:
                boot += d
        except socket.timeout:
            pass

    s.sendall(frame)
    resp = b""
    t0 = time.time()
    while time.time() - t0 < args.read_wait:
        try:
            d = s.recv(4096)
            if not d:
                break
            resp += d
        except socket.timeout:
            pass

    s.close()
    p.terminate()
    try:
        p.wait(timeout=2)
    except subprocess.TimeoutExpired:
        p.kill()

    print(f"command : {frame.hex(' ')}")
    if boot:
        print(f"boot    : {boot!r}")
    else:
        print("boot    : (nothing — the socket connected after the banner)")
    print(f"reply   : {len(resp)} bytes")
    if not resp:
        print("NO REPLY")
        sys.exit(1)
    for kind, detail in parse_reply(resp, args.dump_frames):
        print(f"  {kind}: {detail}")
    # show the raw reply head for inspection
    print(f"raw     : {resp[:64].hex(' ')}{' ...' if len(resp) > 64 else ''}")


if __name__ == "__main__":
    main()