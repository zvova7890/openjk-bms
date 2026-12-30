#!/usr/bin/env python3
"""
The firmware in QEMU: the JK_BD4A8S4P board (the "jk-bd4a8s4p" machine, not
in upstream QEMU; docs/qemu.md: the 595s, EEPROM, cells, balancer, aux chip,
comparators), the bootloader and the application loaded as on the board's
flash. USART2, where the Bluetooth module sits, is a pty. --machine
stm32f103 for the bare chip.

Interactive: prints the pty for the console, runs until Ctrl-C.

    tools/qemu-board.py
    tools/ble-console/ble-console.py -s /dev/pts/N      # in another terminal

Under gdb from the first instruction (-S: stopped at reset, gdb's continue
starts it; the bootloader's symbols added too):

    tools/qemu-board.py -S
    arm-none-eabi-gdb firmware/jk-bms.elf -ex 'target remote :3333' \\
        -ex 'add-symbol-file bootloader/bootloader.elf'

FreeRTOS tasks are gdb threads there (info threads, thread N, bt): gdb talks
to tools/freertos-gdb-proxy.py, which reads the task lists, in front of
QEMU's stub. On with this firmware; --elf for another build, --no-rtos for
the plain stub.

The real JK app on the phone: the PC plays the Bluetooth module (BLE
peripheral; tools/ble-bridge.py on USART2), advertised as NAME until the
firmware renames it (AT+NAME):

    tools/qemu-board.py --ble [NAME]

Other USARTs on ptys: -u 1,2 (each printed; the first listed is the one
--send uses).

One image, the whole flash (make -C firmware full):

    tools/qemu-board.py --image firmware/jk-bms-full.bin

The flash is a file the firmware erases and programs, kept over resets;
--flash FILE keeps it after the run too (made from the images the first
time, used as it is after), to test an upgrade and what boots after it:

    tools/qemu-board.py --flash /tmp/f.bin --fw old.bin   # then upgrade ...
    tools/qemu-board.py --flash /tmp/f.bin                # ... and boot it

The 100 A board (JK_B1A8S10P): --machine jk-b1a8s10p (32 KB of RAM; on the
default jk-bd4a8s4p its stack is past the end of RAM):

    tools/qemu-board.py --machine jk-b1a8s10p

Scripted: console lines (and QEMU monitor commands, starting with !) at
times in seconds from the start, then prints what came back.

    tools/qemu-board.py --send "status@3"
    tools/qemu-board.py --send "uptime@3" "!qom-set /machine/soc/gpio[0] ext-driven 0@4" \\
        "!info registers@6"

--buzzer plays the board's buzzer (PA15) on this computer, through pw-cat
(PipeWire): a square wave at the tone the board model reports.

The monitor's qom-set on a GPIO port's ext-driven / ext-level sets what the
outside drives on its pins: ext-driven 0 on port A lets go of PA3, the
Bluetooth module's TX (powered off): the USART sees a break.
"""

import argparse
import os
import re
import select
import signal
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import tty

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LOCAL_QEMU = os.path.join(ROOT, "qemu/src/qemu-11.1.4/build-f103/qemu-system-arm")


def find_qemu(arg):
    for q in (arg, os.environ.get("QEMU"), LOCAL_QEMU if os.path.exists(LOCAL_QEMU) else None,
              shutil.which("qemu-system-arm")):
        if q:
            return q
    sys.exit("no qemu-system-arm: --qemu or QEMU=")


class Buzzer:
    """The buzzer's tone as a square wave, out through pw-cat (or raw s16
    mono samples to a file). The board model stamps each change with QEMU's
    virtual time; changes play at those times on a wall clock line that
    starts at the first one and moves later when one comes in late (QEMU
    busy, the output read late), so each tone keeps its length. A thread
    writes 10 ms pieces, about 40 ms ahead"""

    RATE = 48000
    PIECE = RATE // 100
    AHEAD = 0.04
    DELAY = 0.05		# the first change: this long after it came

    def __init__(self, raw=None):
        if raw:
            self.p = subprocess.Popen(["cat"], stdin=subprocess.PIPE, stdout=open(raw, "wb"))
        else:
            player = shutil.which("pw-cat")
            if not player:
                sys.exit("--buzzer: no pw-cat (PipeWire)")
            self.p = subprocess.Popen([player, "--playback", "--format", "s16", "--rate", str(self.RATE),
                                       "--channels", "1", "--latency", "20ms", "--raw", "-"],
                                      stdin=subprocess.PIPE, stderr=subprocess.DEVNULL)
        self.t0 = time.monotonic()
        self.events = []			# (sample number, hz), in order
        self.base = None			# wall seconds since t0 minus virtual seconds
        self.lock = threading.Lock()
        self.hz, self.phase = 0, 0.0
        self.stop = False
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        done = 0
        amp = 6000
        while not self.stop:
            if done >= (time.monotonic() - self.t0 + self.AHEAD) * self.RATE:
                time.sleep(0.005)
                continue
            out = bytearray()
            for k in range(done, done + self.PIECE):
                with self.lock:
                    while self.events and self.events[0][0] <= k:
                        self.hz = self.events.pop(0)[1]
                hz = self.hz
                v = 0
                if hz:
                    self.phase = (self.phase + hz / self.RATE) % 1.0
                    v = amp if self.phase < 0.5 else -amp
                out += v.to_bytes(2, "little", signed=True)
            try:
                self.p.stdin.write(out)
                self.p.stdin.flush()
            except (BrokenPipeError, ValueError):
                return
            done += self.PIECE

    def line(self, line):
        """True if the line was the board's buzzer report"""
        m = re.search(r"jk-board: ([\d.]+) s buzzer (?:(\d+) Hz|off)", line)
        if not m:
            return False
        vt, hz = float(m.group(1)), int(m.group(2) or 0)
        now = time.monotonic() - self.t0
        with self.lock:
            # the earliest it can still play: after what is already written
            soon = now + self.AHEAD
            if self.base is None or vt + self.base < soon:
                self.base = soon + (self.DELAY if self.base is None else 0) - vt
            self.events.append((int((vt + self.base) * self.RATE), hz))
        return True

    def close(self):
        self.stop = True
        try:
            self.p.stdin.close()
        except OSError:
            pass
        self.p.terminate()
        self.p.wait()


FLASH_SIZE = 128 * 1024


def make_flash(path, image=None, boot=None, fw=None, size=FLASH_SIZE):
    """A flash file (stm32f1-flash.file): erased (0xff), the whole-flash image
    at 0, or the bootloader at 0 and the application at 0x2000"""
    flash = bytearray(b"\xff" * size)
    parts = [(0, image)] if image else [(0, boot), (0x2000, fw)]
    for at, name in parts:
        if not name:
            continue
        with open(name, "rb") as f:
            data = f.read()
        if at + len(data) > size:
            sys.exit(f"{name}: {len(data)} bytes at 0x{at:x}: past the {size // 1024} KB flash")
        flash[at:at + len(data)] = data
    with open(path, "wb") as f:
        f.write(flash)


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def monitor(path, command):
    """One monitor command, its output lines"""
    s = socket.socket(socket.AF_UNIX)
    s.connect(path)
    s.settimeout(0.5)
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
    text = re.sub(r"\x1b\[[0-9;]*[A-Za-z]", "", out.decode(errors="replace"))
    return [l for l in text.replace("\r", "").splitlines()
            if l.strip() and not l.startswith("QEMU ") and not l.startswith("(qemu)")]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--fw", default=os.path.join(ROOT, "firmware/jk-bms.bin"))
    ap.add_argument("--boot", default=os.path.join(ROOT, "bootloader/bootloader.bin"))
    ap.add_argument("--image", help="the whole flash in one file instead (make -C firmware full: "
                    "firmware/jk-bms-full.bin)")
    ap.add_argument("--uid", metavar="HEX",
                    help="the chip's unique ID (0x1ffff7e8), 24 hex digits in memory order")
    ap.add_argument("--qemu", help="qemu-system-arm with the stm32f103 machines")
    ap.add_argument("--machine", default="jk-bd4a8s4p",
                    help="jk-bd4a8s4p (the 40 A board: 595s, EEPROM, cells; default), jk-b1a8s10p "
                    "(the 100 A board, 32 KB of RAM: its builds need it), jk-b1a8s10p-20k "
                    "(the same with 20 KB, an M3: MCU=HK32F103CBT6A builds) or stm32f103 "
                    "(the bare chip)")
    ap.add_argument("--chip", choices=("F", "H"), type=str.upper,
                    help="jk-b1a8s10p: the MCU stock V21 sees, its hardware version letter: F (the "
                    "APM32F402, a Cortex-M4; default) or H (a Cortex-M3 with the debug ROM table IDs "
                    "stock calls H: the ChipSea of the V21H board; only its IDs and core, the RAM stays 32 KB)")
    ap.add_argument("--flash", metavar="FILE",
                    help="the flash, 128 KB, read and written in place: erases and programs (an "
                         "upgrade) kept, also over a reset. Made from --image or --boot/--fw when it "
                         "doesn't exist; when it does, those are ignored. Default: made in a temp dir, "
                         "not kept")
    ap.add_argument("--eeprom", metavar="FILE",
                    help="the board's EEPROM, 4 KB, read and written in place (copy a backup first). "
                         "Default: blank, not kept")
    ap.add_argument("--cells", metavar="MV[,MV..]",
                    help="cell voltages, mV (one value: all 8; default 3300 each)")
    ap.add_argument("--set", action="append", default=[], metavar="PROP=VALUE",
                    help="a board property before the start (docs/qemu.md): load-ma=-5000, temp4=650, "
                         "short-ok=false, mv-per-ah=100, wire-mohm2=900, noise-mv=1 ...")
    ap.add_argument("--qmp", metavar="SOCKET", help="a QMP socket (tests: qom-set /machine/board ...)")
    ap.add_argument("-u", "--usart", default="2", metavar="N[,N]",
                    help="the USARTs (1..3) given a pty, default 2 (the Bluetooth module's); "
                    "the first one listed is the console --send talks to")
    ap.add_argument("--ble", nargs="?", const="JK-QEMU", metavar="NAME",
                    help="USART2 to the real JK app: the PC as the Bluetooth module (tools/ble-bridge.py), "
                    "advertised as NAME until the firmware sends AT+NAME (stock does)")
    ap.add_argument("--ble-mac", metavar="MAC", help="the MAC in the advertised manufacturer data "
                    "(default: the PC adapter's)")
    ap.add_argument("--gdb", type=int, metavar="PORT", help="gdb stub on this port")
    ap.add_argument("--elf", help="the ELF for FreeRTOS threads in gdb (default: firmware/jk-bms.elf "
                    "with --fw, or with --image firmware/jk-bms-full.bin)")
    ap.add_argument("--no-rtos", action="store_true", help="gdb straight to QEMU's stub, one thread")
    ap.add_argument("-S", "--wait", action="store_true",
                    help="CPU stopped at reset until gdb says continue (gdb stub on 3333 unless --gdb)")
    ap.add_argument("--log", help="QEMU's log file (-d guest_errors,unimp)")
    ap.add_argument("--send", nargs="+", metavar="LINE@S", help="scripted: lines at times, then exit")
    ap.add_argument("--aux", metavar="SOCKET", help="the aux chip's line (PB2, 2400 baud) from a unix "
                    "socket QEMU listens on: what's written there arrives as aux bytes")
    ap.add_argument("--no-icount", action="store_true",
                    help="virtual time from the host clock, not instruction counts (-icount shift=auto): faster, "
                    "but interrupts can come later than a UART byte: per-byte receivers (stock) lose bytes")
    ap.add_argument("--buzzer", action="store_true",
                    help="play the board's buzzer here (pw-cat); the board model's buzzer property")
    ap.add_argument("--buzzer-raw", metavar="FILE",
                    help="with --buzzer: its samples to FILE instead (s16, mono, 48 kHz)")
    ap.add_argument("-q", "--qemu-arg", action="append", default=[], metavar="ARG",
                    help="one more QEMU argument (repeatable)")
    args = ap.parse_args()

    tmp = tempfile.mkdtemp(prefix="qemu-board-")
    mon = os.path.join(tmp, "monitor.sock")
    cmd = [find_qemu(args.qemu), "-M", args.machine, "-nographic",
           "-monitor", f"unix:{mon},server,nowait",
           ]
    usarts = [int(u) for u in args.usart.split(",")]
    if any(u not in (1, 2, 3) for u in usarts) or len(set(usarts)) != len(usarts):
        sys.exit("--usart: 1, 2, 3, comma separated")
    for n in (1, 2, 3):					# -serial in order: USART1..3
        cmd += ["-serial", "pty" if n in usarts else "null"]
    # The flash: a file the chip erases and programs (not a loader: that
    # would put the images back at every reset, undoing an upgrade)
    flash = os.path.abspath(args.flash) if args.flash else os.path.join(tmp, "flash.bin")
    if args.flash and os.path.exists(flash):
        print(f"flash: {args.flash} as it is (--image / --boot / --fw not used)", file=sys.stderr)
    else:
        make_flash(flash, args.image, args.boot, args.fw)
    cmd += ["-global", f"stm32f1-flash.file={flash}"]
    if args.uid:
        uid = args.uid.replace(" ", "")
        cmd += ["-global", f"stm32f103-soc.uid={uid}"]
    if args.wait and not args.gdb:
        args.gdb = 3333
    elf = args.elf
    if not elf and (not args.image or os.path.basename(args.image) == "jk-bms-full.bin"):
        elf = os.path.join(ROOT, "firmware/jk-bms.elf")
    rtos = args.gdb and not args.no_rtos and elf and os.path.exists(elf)
    stub = free_port() if rtos else args.gdb
    if args.gdb:
        cmd += ["-gdb", f"tcp:127.0.0.1:{stub}" if rtos else f"tcp::{stub}"]
    board = args.machine in ("jk-bd4a8s4p", "jk-b1a8s10p", "jk-b1a8s10p-20k")	# the same board model
    sets = []						# /machine/board properties
    if args.cells:
        if not board:
            sys.exit("--cells: the jk-bd4a8s4p machine")
        cells = [int(v) for v in args.cells.split(",")]
        cells = cells * 8 if len(cells) == 1 else cells
        if len(cells) != 8:
            sys.exit("--cells: one value or 8")
        sets += [f"cell{n} {mv}" for n, mv in enumerate(cells)]
    if args.aux and board:
        sets.append("aux false")			# the socket plays the aux chip
    if args.buzzer:
        if not board:
            sys.exit("--buzzer: the jk-bd4a8s4p / jk-b1a8s10p machines")
        sets.append("buzzer true")
    for kv in args.set:
        if not board:
            sys.exit("--set: the jk-bd4a8s4p / jk-b1a8s10p machines")
        sets.append(kv.replace("=", " ", 1))
    if args.wait or sets:
        cmd += ["-S"]					# set before the first instruction
    if args.log:
        cmd += ["-d", "guest_errors,unimp", "-D", args.log]
    if args.aux:
        cmd += ["-chardev", f"socket,id=aux,path={args.aux},server=on,wait=off",
                "-device", "stm32f1-pin-uart,chardev=aux,port=1,pin=2,baud=2400"]
    if args.eeprom:
        cmd += ["-global", f"gpio-i2c-eeprom.file={os.path.abspath(args.eeprom)}"]
    if args.qmp:
        cmd += ["-qmp", f"unix:{args.qmp},server=on,wait=off"]
    if not args.no_icount:
        cmd += ["-icount", "shift=auto"]
    if args.chip:
        if args.machine != "jk-b1a8s10p":
            sys.exit("--chip: the jk-b1a8s10p machine")
        if args.chip == "H":
            cmd += ["-cpu", "cortex-m3", "-global", "stm32f103-soc.rom-pid=0x05529b05"]
    cmd += args.qemu_arg
    signal.signal(signal.SIGTERM, lambda *a: (_ for _ in ()).throw(KeyboardInterrupt))
    buzzer = Buzzer(args.buzzer_raw) if args.buzzer else None	# ready before the first tone
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    ptys = {}						# USART number: pty
    while len(ptys) < len(usarts):
        line = p.stdout.readline()
        if not line:
            sys.exit("qemu ended")
        m = re.search(r"(/dev/pts/\d+) \(label serial(\d)\)", line)	# serialN: USART N+1
        if m:
            ptys[int(m.group(2)) + 1] = m.group(1)
    pts = ptys[usarts[0]]
    while not os.path.exists(mon):
        time.sleep(0.01)
    if sets:
        for kv in sets:
            out = monitor(mon, f"qom-set /machine/board {kv}")
            err = [l for l in out if "rror" in l or "not found" in l]
            if err:
                p.terminate()
                sys.exit(f"--set {kv}: {err[0].strip()}")
        if not args.wait:
            monitor(mon, "cont")
    bridge = None
    if args.ble:
        if 2 not in ptys:
            sys.exit("--ble: USART2 needs its pty (-u)")
        if not args.no_icount:
            print("--ble: this firmware wants --no-icount (with icount its idle stretches its "
                  "delays and the app gives up; docs/qemu.md); stock needs icount", flush=True)
        bridge = subprocess.Popen([sys.executable, os.path.join(ROOT, "tools/ble-bridge.py"),
                                   "--tty", ptys[2], "--name", args.ble,
                                   "--log", os.path.join(ROOT, "tmp/ble-bridge.log")]
                                  + (["--mac", args.ble_mac] if args.ble_mac else []))
    rest = []						# QEMU's other output
    def read_qemu():
        for line in p.stdout:
            if not (buzzer and buzzer.line(line)):
                rest.append(line)
    reader = threading.Thread(target=read_qemu, daemon=True)
    reader.start()
    proxy = None
    if rtos:
        proxy = subprocess.Popen([sys.executable, os.path.join(ROOT, "tools/freertos-gdb-proxy.py"),
                                  "--elf", elf, "--upstream", f"127.0.0.1:{stub}", "--port", str(args.gdb)],
                                 stderr=subprocess.DEVNULL)

    try:
        if not args.send:
            for n in usarts:
                if n == 2 and bridge:
                    print(f"USART2:  {ptys[n]}   to the JK app over Bluetooth (ble-bridge)", flush=True)
                    continue
                print(f"USART{n}:  {ptys[n]}" + (f"   (tools/ble-console/ble-console.py -s {ptys[n]})"
                                                if n == 2 else ""), flush=True)
            print(f"monitor: socat - UNIX-CONNECT:{mon}", flush=True)
            if args.gdb:
                print(f"gdb:     arm-none-eabi-gdb {os.path.relpath(elf) if rtos else '<elf>'} "
                      f"-ex 'target remote :{args.gdb}'"
                      + ("   (stopped at reset: continue to start)" if args.wait else "")
                      + ("\n         FreeRTOS tasks as threads: info threads, thread N, bt" if rtos else ""),
                      flush=True)
            print("Ctrl-C to stop", flush=True)
            p.wait()
            reader.join(2)
            rest = "".join(rest)
            print(rest, end="")		# its errors; the board's power-off note
            print(f"qemu ended: {p.returncode}"
                  + (" (the firmware let go of the power hold: the board switched itself off;"
                     " --set power-off-exits=false keeps it running)"
                     if "power hold released" in rest else ""))
            return
        script(pts, mon, args.send)
        if p.poll() is not None:
            print(f"\nqemu ended: {p.returncode}"
                  + (" (the board switched itself off)" if not p.returncode else ""))
    except KeyboardInterrupt:
        pass
    finally:
        for sub in (bridge,):
            if sub:
                sub.terminate()
                sub.wait()
        if proxy:
            proxy.terminate()
            proxy.wait()
        if buzzer:
            buzzer.close()
        p.terminate()
        p.wait()
        shutil.rmtree(tmp, ignore_errors=True)


def script(pts, mon, send):
    steps = []
    for a in send:
        c, _, t = a.rpartition("@")
        steps.append((float(t), c))
    steps.sort()
    end = (steps[-1][0] if steps else 0) + 3
    fd = os.open(pts, os.O_RDWR | os.O_NOCTTY)
    tty.setraw(fd)
    t0 = time.monotonic()
    out = sys.stdout.buffer
    for at, c in steps + [(end, None)]:
        while time.monotonic() - t0 < at:
            r, _, _ = select.select([fd], [], [], 0.05)
            if r:
                out.write(os.read(fd, 4096))
                out.flush()
        if c is None:
            break
        if c.startswith("!"):
            for l in monitor(mon, c[1:]):
                out.write(f"[monitor] {l}\n".encode())
        else:
            os.write(fd, (c + "\r\n").encode())
    os.close(fd)


if __name__ == "__main__":
    main()
