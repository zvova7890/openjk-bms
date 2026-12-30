#!/usr/bin/env python3
"""
FreeRTOS tasks as gdb threads: a GDB remote protocol proxy between gdb and a
stub that knows nothing of them (QEMU's gdbstub, Black Magic Probe). With it
gdb's own commands work per task: info threads, thread N, bt, frame, info
registers, thread apply all bt.

    tools/freertos-gdb-proxy.py --elf firmware/jk-bms.elf --upstream localhost:1234 --port 3333
    tools/freertos-gdb-proxy.py --elf firmware/jk-bms.elf --upstream /dev/ttyACM0 --port 3333

    arm-none-eabi-gdb firmware/jk-bms.elf -ex 'target extended-remote :3333'

(tools/qemu-board.py --gdb / -S starts it in front of QEMU on its own.)

Each task is a thread, its id the TCB address; the one running is the stub's
real registers, the others' registers are the ones the ARM_CM3 port saved on
the task's stack when it was switched out (r4..r11, then the exception frame
r0..r3, r12, lr, pc, xPSR). Their registers are read-only. Stepping and
continuing act on the CPU, whatever thread is selected: the task running
moves on. Before the scheduler starts there's one thread, the CPU.

The TCB and list layouts come from the ELF's debug info (asked of gdb once
at start), the task lists from target memory at each stop.
"""

import argparse
import os
import re
import select
import socket
import subprocess
import sys
import tty

EXC_RETURN_MIN = 0xfffffff0


# ---------------------------------------------------------------------------
# Layout from the ELF

def elf_layout(elf, gdb):
    """FreeRTOS symbols and struct offsets, through gdb on the ELF"""
    exprs = {
        "current": "(unsigned)&pxCurrentTCB",
        "ready": "(unsigned)&pxReadyTasksLists",
        "ready_size": "sizeof(pxReadyTasksLists)",
        "delayed1": "(unsigned)&xDelayedTaskList1",
        "delayed2": "(unsigned)&xDelayedTaskList2",
        "pending": "(unsigned)&xPendingReadyList",
        "suspended": "(unsigned)&xSuspendedTaskList",
        "deleted": "(unsigned)&xTasksWaitingTermination",
        "running": "(unsigned)&xSchedulerRunning",
        "list_size": "sizeof(List_t)",
        "list_end": "(unsigned)&((List_t*)0)->xListEnd",
        "item_next": "(unsigned)&((ListItem_t*)0)->pxNext",
        "item_owner": "(unsigned)&((ListItem_t*)0)->pvOwner",
        "item_container": "(unsigned)&((ListItem_t*)0)->pvContainer",
        "tcb_state": "(unsigned)&((TCB_t*)0)->xStateListItem",
        "tcb_event": "(unsigned)&((TCB_t*)0)->xEventListItem",
        "tcb_prio": "(unsigned)&((TCB_t*)0)->uxPriority",
        "tcb_stack": "(unsigned)&((TCB_t*)0)->pxStack",
        "tcb_name": "(unsigned)&((TCB_t*)0)->pcTaskName",
        "name_len": "sizeof(((TCB_t*)0)->pcTaskName)",
    }
    cmd = [gdb, "-nx", "-batch", elf]
    for e in exprs.values():
        cmd += ["-ex", f"print/x {e}"]
    out = subprocess.run(cmd, capture_output=True, text=True).stdout
    vals = re.findall(r"^\$\d+ = (0x[0-9a-f]+)", out, re.M)
    if len(vals) != len(exprs):
        sys.exit(f"{elf}: no FreeRTOS layout (debug info?):\n{out}")
    lay = {k: int(v, 16) for k, v in zip(exprs, vals)}
    lay["priorities"] = lay["ready_size"] // lay["list_size"]
    return lay


# ---------------------------------------------------------------------------
# Remote protocol

def checksum(data):
    return sum(data) & 0xff


def frame(data):
    return b"$" + data + b"#%02x" % checksum(data)


def unrle(data):
    """Run-length decoding of a reply ("x*" + repeat count + 29)"""
    out = bytearray()
    i = 0
    while i < len(data):
        c = data[i]
        if c == ord("*") and out:
            out += bytes([out[-1]]) * (data[i + 1] - 29)
            i += 2
            continue
        out.append(c)
        i += 1
    return bytes(out)


class Link:
    """One end: a socket or a serial device, packets with acks"""

    def __init__(self, fd, name):
        self.fd = fd
        self.name = name
        self.buf = b""

    def fileno(self):
        return self.fd

    def write(self, data):
        while data:
            n = os.write(self.fd, data)
            data = data[n:]

    def fill(self, timeout=None):
        r, _, _ = select.select([self.fd], [], [], timeout)
        if not r:
            return False
        d = os.read(self.fd, 65536)
        if not d:
            raise EOFError(self.name)
        self.buf += d
        return True

    def take(self):
        """The next thing in the buffer: b'+', b'-', b'\\x03', a packet's data
        (as bytes after '$'), or None if incomplete"""
        while self.buf:
            c = self.buf[:1]
            if c in (b"+", b"-", b"\x03"):
                self.buf = self.buf[1:]
                return ("ack" if c == b"+" else "nak" if c == b"-" else "break"), None
            if c == b"$":
                end = self.buf.find(b"#")
                if end < 0 or len(self.buf) < end + 3:
                    return None, None
                data = self.buf[1:end]
                self.buf = self.buf[end + 3:]
                return "packet", data
            self.buf = self.buf[1:]		# noise
        return None, None

    def next(self, timeout=None):
        while True:
            kind, data = self.take()
            if kind:
                return kind, data
            if not self.fill(timeout):
                return None, None

    def send_packet(self, data):
        """Sends and waits for its ack (resends on a nak)"""
        while True:
            self.write(frame(data))
            while True:
                kind, _ = self.next()
                if kind == "ack":
                    return
                if kind == "nak":
                    break
                # anything else while waiting for an ack: keep it
                raise RuntimeError(f"{self.name}: {kind} while waiting for an ack")


# ---------------------------------------------------------------------------
# The proxy

class Proxy:
    def __init__(self, gdb, up, lay, verbose):
        self.gdb = gdb
        self.up = up
        self.lay = lay
        self.verbose = verbose
        self.selected = 0		# Hg: 0 / -1 any, else a TCB
        self.tasks = None		# cache for this stop: [(tcb, state)], current
        self.current = 0
        self.layout = None		# {name: (remote number, g offset, bytes)}

    def log(self, *a):
        if self.verbose:
            print(*a, file=sys.stderr, flush=True)

    # -- upstream access -------------------------------------------------

    def request(self, data, allow_break=False):
        """A packet upstream and its reply. With allow_break a 0x03 from gdb
        is passed on meanwhile (the target running)"""
        self.log("->", data[:80])
        self.up.send_packet(data)
        while True:
            fds = [self.up.fd] + ([self.gdb.fd] if allow_break else [])
            kind, pkt = self.up.take()
            if kind == "packet":
                self.up.write(b"+")
                self.log("<-", pkt[:80])
                return pkt
            if kind:
                continue			# stray acks
            r, _, _ = select.select(fds, [], [])
            if self.up.fd in r:
                self.up.fill()
            if allow_break and self.gdb.fd in r:
                self.gdb.fill()
                while self.gdb.buf[:1] == b"\x03":
                    self.gdb.buf = self.gdb.buf[1:]
                    self.log("-> break")
                    self.up.write(b"\x03")

    def mem(self, addr, n):
        out = b""
        while n > 0:
            k = min(n, 256)
            r = unrle(self.request(b"m%x,%x" % (addr, k)))
            if r.startswith(b"E") or len(r) != 2 * k:
                raise IOError(f"memory 0x{addr:08x}")
            out += bytes.fromhex(r.decode())
            addr += k
            n -= k
        return out

    def u32(self, addr):
        return int.from_bytes(self.mem(addr, 4), "little")

    def xfer(self, annex):
        out = b""
        while True:
            r = self.request(b"qXfer:features:read:%s:%x,%x" % (annex, len(out), 0x800))
            if not r or r[:1] not in (b"m", b"l"):
                return out
            out += r[1:]
            if r[:1] == b"l":
                return out

    def regs_layout(self):
        """The stub's register order (its target description): what goes where
        in g, by name"""
        if self.layout is not None:
            return self.layout
        regs, todo, done, = [], [b"target.xml"], set()
        while todo:
            annex = todo.pop(0)
            if annex in done:
                continue
            done.add(annex)
            xml = self.xfer(annex).decode(errors="replace")
            todo += [h.encode() for h in re.findall(r'<xi:include href="([^"]+)"', xml)]
            regs += [(m.group(0)) for m in re.finditer(r"<reg [^>]*>", xml)]
        lay, num, off = {}, 0, 0
        parsed = []
        for r in regs:
            name = re.search(r'name="([^"]+)"', r).group(1)
            bits = int(re.search(r'bitsize="(\d+)"', r).group(1))
            m = re.search(r'regnum="(\d+)"', r)
            num = int(m.group(1)) if m else num
            parsed.append((num, name, bits // 8))
            num += 1
        for num, name, size in sorted(parsed):
            lay[name.lower()] = (num, off, size)
            off += size
        self.layout = lay
        self.log("registers:", {k: v[:2] for k, v in lay.items() if v[0] < 40})
        return lay

    # -- FreeRTOS --------------------------------------------------------

    def scan(self):
        """The tasks, from the lists; cached until the target runs"""
        if self.tasks is not None:
            return self.tasks
        L = self.lay
        self.tasks = []
        self.current = 0
        try:
            if not self.u32(L["running"]):
                return self.tasks
            self.current = self.u32(L["current"])
            lists = [(L["ready"] + p * L["list_size"], "ready") for p in range(L["priorities"])]
            lists += [(L["pending"], "ready"), (L["delayed1"], "blocked"), (L["delayed2"], "blocked"),
                      (L["suspended"], "suspended"), (L["deleted"], "deleted")]
            seen = set()
            for lst, state in lists:
                end = lst + L["list_end"]
                item = self.u32(end + L["item_next"])
                for _ in range(64):
                    if item == end or item == 0:
                        break
                    tcb = self.u32(item + L["item_owner"])
                    if tcb and tcb not in seen:
                        seen.add(tcb)
                        self.tasks.append((tcb, "running" if tcb == self.current else state))
                    item = self.u32(item + L["item_next"])
            if self.current and self.current not in seen:
                self.tasks.insert(0, (self.current, "running"))
            # Suspended with a timeout-free wait sits there too: blocked if
            # its event item is in some list
            fixed = []
            for tcb, state in self.tasks:
                if state == "suspended" and self.u32(tcb + L["tcb_event"] + L["item_container"]):
                    state = "blocked"
                fixed.append((tcb, state))
            self.tasks = fixed
        except IOError as e:
            self.log("scan:", e)
            self.tasks = []
        return self.tasks

    def task_ids(self):
        t = self.scan()
        return [tcb for tcb, _ in t] if t else [1]

    def real(self, tid):
        """Whether thread tid is the CPU's own registers"""
        return tid in (0, -1, 1) or tid == self.current or not self.scan()

    def name(self, tcb):
        raw = self.mem(tcb + self.lay["tcb_name"], self.lay["name_len"])
        return raw.split(b"\0")[0].decode(errors="replace")

    def extra(self, tid):
        if not self.scan():
            return "CPU (no scheduler yet)"
        state = dict(self.scan()).get(tid, "?")
        L = self.lay
        try:
            prio = self.u32(tid + L["tcb_prio"])
            stack = self.u32(tid + L["tcb_stack"])
            free = 0
            while free < 4096:
                chunk = self.mem(stack + free, 64)
                n = len(chunk) - len(chunk.lstrip(b"\xa5"))
                free += n
                if n < 64:
                    break
            return f"{self.name(tid)} {state} prio {prio} stack free {free}"
        except IOError:
            return state

    def saved_regs(self, tcb):
        """{name: value} from the task's stack"""
        top = self.u32(tcb)
        w = [int.from_bytes(b, "little") for b in
             (lambda m: [m[i:i + 4] for i in range(0, 64, 4)])(self.mem(top, 64))]
        r = {}
        for i in range(8):
            r[f"r{4 + i}"] = w[i]			# r4..r11
        r["r0"], r["r1"], r["r2"], r["r3"], r["r12"], r["lr"], r["pc"], xpsr = w[8:16]
        r["sp"] = r["psp"] = top + 64 + (4 if xpsr & (1 << 9) else 0)
        r["xpsr"] = xpsr & ~0x1ff			# thread mode
        r["control"] = 2				# on PSP
        return r

    # -- packets from gdb ------------------------------------------------

    def tid(self, s):
        s = s.decode()
        if s.startswith("p"):			# multiprocess form
            s = s.split(".")[-1]
        return -1 if s == "-1" else int(s, 16)

    def stop_reply(self, pkt):
        """A stop: the lists are read again, the thread named is the task running"""
        self.tasks = None
        self.selected = 0
        if pkt[:1] not in (b"T", b"S"):
            return pkt
        cur = self.task_ids()[0] if not self.scan() else self.current
        sig = pkt[1:3]
        rest = re.sub(rb"thread:[^;]*;", b"", pkt[3:]) if pkt[:1] == b"T" else b""
        return b"T" + sig + b"thread:%x;" % cur + rest

    def handle(self, pkt):
        """The reply for gdb, or None to forward the packet as is"""
        if pkt.startswith(b"qSupported"):
            r = self.request(pkt)
            feats = [f for f in r.split(b";") if not f.startswith((b"multiprocess", b"qXfer:threads",
                                                                  b"QStartNoAckMode", b"QThreadEvents",
                                                                  b"QNonStop"))]
            return b";".join(feats)
        if pkt == b"QStartNoAckMode":
            return b""
        if pkt.startswith(b"H"):
            if pkt[1:2] == b"g":
                self.selected = self.tid(pkt[2:])
            return b"OK"			# one CPU: nothing to tell the stub
        if pkt == b"qfThreadInfo":
            return b"m" + b",".join(b"%x" % t for t in self.task_ids())
        if pkt == b"qsThreadInfo":
            return b"l"
        if pkt == b"qC":
            return b"QC%x" % (self.current if self.scan() else 1)
        if pkt.startswith(b"T"):
            t = self.tid(pkt[1:])
            return b"OK" if t in self.task_ids() or t in (0, -1) else b"E01"
        if pkt.startswith(b"qThreadExtraInfo,"):
            return self.extra(self.tid(pkt[17:])).encode().hex().encode()
        if pkt == b"g" and not self.real(self.selected):
            lay = self.regs_layout()
            real = unrle(self.request(b"g"))
            regs = self.saved_regs(self.selected)
            b = bytearray.fromhex(real.decode())
            for name, v in regs.items():
                if name in lay:
                    _, off, size = lay[name]
                    if off + size <= len(b):
                        b[off:off + size] = v.to_bytes(size, "little")
            return b.hex().encode()
        if pkt.startswith(b"p") and not self.real(self.selected):
            n = int(pkt[1:], 16)
            regs = self.saved_regs(self.selected)
            for name, (num, _, size) in self.regs_layout().items():
                if num == n and name in regs:
                    return regs[name].to_bytes(size, "little").hex().encode()
            return None
        if pkt[:1] in (b"G", b"P") and not self.real(self.selected):
            return b"E01"			# a switched-out task's registers: read only
        if pkt.startswith(b"vCont;"):
            # One CPU: the first action, without its thread
            act = pkt[6:].split(b";")[0].split(b":")[0]
            return self.run(b"vCont;" + act)
        if pkt.startswith(b"vCont?"):
            return b"vCont;c;C;s;S"
        if pkt[:1] in (b"c", b"s", b"C", b"S") or pkt.startswith((b"vAttach", b"vRun")):
            return self.run(pkt)
        if pkt == b"?":
            return self.stop_reply(self.request(pkt))
        return None

    def run(self, pkt):
        self.tasks = None
        return self.stop_reply(self.request(pkt, allow_break=True))

    def serve(self):
        while True:
            kind, pkt = self.gdb.next()
            if kind is None:
                continue
            if kind == "break":
                self.up.write(b"\x03")
                continue
            if kind != "packet":
                continue
            self.gdb.write(b"+")
            self.log("gdb>", pkt[:80])
            reply = self.handle(pkt)
            if reply is None:
                reply = self.request(pkt)
                if pkt[:1] in (b"M", b"X", b"G", b"P"):
                    self.tasks = None		# memory or registers changed
            self.log("gdb<", reply[:80])
            self.gdb.send_packet(reply)


def open_upstream(spec):
    if os.path.exists(spec):			# a serial device (Black Magic Probe)
        fd = os.open(spec, os.O_RDWR | os.O_NOCTTY)
        tty.setraw(fd)
        return Link(fd, spec)
    host, _, port = spec.rpartition(":")
    s = socket.create_connection((host or "localhost", int(port)))
    s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    return Link(s.detach(), spec)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--elf", required=True, help="the firmware ELF (FreeRTOS symbols, debug info)")
    ap.add_argument("--upstream", required=True, metavar="HOST:PORT|DEVICE",
                    help="the gdb stub: QEMU's -gdb port or the probe's serial device")
    ap.add_argument("--port", type=int, default=3333, help="where gdb connects")
    ap.add_argument("--gdb", default="arm-none-eabi-gdb", help="gdb, to read the ELF's layout")
    ap.add_argument("-v", "--verbose", action="store_true", help="log the packets")
    args = ap.parse_args()

    lay = elf_layout(args.elf, args.gdb)
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", args.port))
    srv.listen(1)
    print(f"freertos-gdb-proxy: :{args.port} -> {args.upstream}", file=sys.stderr, flush=True)
    while True:
        c, _ = srv.accept()
        c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        try:
            up = open_upstream(args.upstream)
        except OSError as e:
            print(f"upstream {args.upstream}: {e}", file=sys.stderr)
            c.close()
            continue
        try:
            Proxy(Link(c.detach(), "gdb"), up, lay, args.verbose).serve()
        except (EOFError, OSError, RuntimeError) as e:
            print(f"freertos-gdb-proxy: {e}; waiting for gdb again", file=sys.stderr, flush=True)
        finally:
            for link in (up,):
                try:
                    os.close(link.fd)
                except OSError:
                    pass


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
