#!/usr/bin/env python3
"""
Current calibration table for the BMS, interactive, over Bluetooth.

The aux chip reports the current as counts (~77 mA each). This walks the
charger (or a load, --dir discharge) through a range of currents, reads
the BMS's counts at each, and writes a counts -> mA table to the BMS
(`cal table`, up to 16 points per direction, linear in between, the end
segments extended). With a table the old factor isn't used.

    ./jk-cal-current.py --start 1 --end 10 --step 1
    ./jk-cal-current.py --start 0.5 --end 3 --step 0.5 --dir discharge

1. The walk: for each current from --start to --end by --step it asks you
   to set the charger to it. Enter takes the set value as the truth; or
   type what your meter shows (A); `s` skips the step, `q` ends the walk.
2. Extra points: type any current (A) you set, as many as you like; an
   empty line or q ends. Good for the high end, where the walk may not go.
3. It fits the table, shows each point against it (and against what the
   BMS reported before), and writes it after you confirm.

--factory writes it to the MCU flash instead (the last page, kept by
firmware updates): the board's factory calibration, used whenever there's
no user table in the EEPROM. Past the table's ends the BMS goes on with
the slope of a line fitted through all the points, so a table that only
reaches a few amps still scales the high currents sensibly.

--save FILE keeps the measured points (JSON); --load FILE starts from
them (more can be added, or none: --load with no walk and an empty extra
line just fits and writes them).

Each point averages --samples readings of `aux` (0.5 s apart) and warns
when they spread over more than 2 counts: the current wasn't steady.
--dry-run: everything but the write. Needs the firmware's `cal table`.
"""

import argparse
import asyncio
import json
import re
import statistics
import sys

from bleak import BleakClient, BleakScanner

SERVICE = "0000ffe0-0000-1000-8000-00805f9b34fb"
CHAR = "0000ffe1-0000-1000-8000-00805f9b34fb"
FRAME_HEADER = bytes([0x55, 0xAA, 0xEB, 0x90])
FRAME_LEN = 300
CHUNK = 20
TABLE_MAX = 16
AUX_RE = re.compile(r"current (-?\d+) mA, charge raw (\d+), discharge raw (\d+)")


class Link:
    """The console over Bluetooth: text in, JK frames skipped"""

    def __init__(self, client):
        self.client = client
        self.buf = bytearray()
        self.text = ""
        self.changed = asyncio.Event()

    def feed(self, data):
        self.buf += data
        while True:
            i = self.buf.find(FRAME_HEADER)
            if i < 0:
                keep = 0
                for k in range(len(FRAME_HEADER) - 1, 0, -1):
                    if self.buf.endswith(FRAME_HEADER[:k]):
                        keep = k
                        break
                self.add(self.buf[:len(self.buf) - keep])
                del self.buf[:len(self.buf) - keep]
                return
            self.add(self.buf[:i])
            del self.buf[:i]
            if len(self.buf) < FRAME_LEN:
                return
            del self.buf[:FRAME_LEN]

    def add(self, data):
        if data:
            self.text += data.decode("utf-8", "replace").replace("\r", "")
            self.changed.set()

    async def send(self, line):
        data = (line + "\r\n").encode()
        for i in range(0, len(data), CHUNK):
            await self.client.write_gatt_char(CHAR, data[i:i + CHUNK], response=False)

    async def ask(self, line, pattern, timeout=5.0):
        """Sends a command, waits for the pattern in what comes back"""
        self.text = ""
        await self.send(line)
        rx = re.compile(pattern)
        end = asyncio.get_running_loop().time() + timeout
        while True:
            m = rx.search(self.text)
            if m:
                return m
            left = end - asyncio.get_running_loop().time()
            if left <= 0:
                raise TimeoutError(f"no answer to '{line}': {self.text.strip()[-200:]!r}")
            self.changed.clear()
            try:
                await asyncio.wait_for(self.changed.wait(), left)
            except asyncio.TimeoutError:
                pass


async def find(args):
    if args.address:
        return args.address
    print("Scanning..." if not args.name else f"Scanning for {args.name}...")
    found = await BleakScanner.discover(timeout=args.scan, return_adv=True)
    hits = []
    for dev, adv in found.values():
        if args.name:
            if adv.local_name == args.name or dev.name == args.name:
                hits.append((adv.rssi, dev))
        elif SERVICE in [u.lower() for u in adv.service_uuids]:
            hits.append((adv.rssi, dev))
    if not hits:
        sys.exit("No BMS found (another client connected? the BMS accepts one)")
    hits.sort(key=lambda h: h[0], reverse=True)
    return hits[0][1]


async def prompt(text):
    return await asyncio.get_running_loop().run_in_executor(None, input, text)


async def sample(link, charge, n):
    """Mean counts and mean reported mA over n aux readings, or None"""
    raws, mas = [], []
    for _ in range(n):
        m = await link.ask("aux", AUX_RE.pattern)
        ma, chg, dsg = int(m[1]), int(m[2]), int(m[3])
        raws.append(chg if charge else dsg)
        mas.append(abs(ma))
        await asyncio.sleep(0.5)
    if max(raws) < 2:
        print("  no current in this direction (counts under 2): is it flowing?")
        return None
    spread = max(raws) - min(raws)
    mean = statistics.mean(raws)
    print(f"  counts {mean:.2f} (spread {spread}), BMS reported {statistics.mean(mas):.0f} mA"
          + ("   WARNING: not steady" if spread > 2 else ""))
    return mean, statistics.mean(mas)


async def take(link, args, set_a):
    """One point at a set current; returns (counts, mA, old mA) or None"""
    while True:
        a = (await prompt(f"Set {set_a:g} A, wait until steady, Enter (or meter A, s skip, q stop): ")).strip()
        if a in ("s", "q"):
            return a
        truth = set_a
        if a:
            try:
                truth = float(a)
            except ValueError:
                print("  a number in A, Enter, s or q")
                continue
        r = await sample(link, args.dir == "charge", args.samples)
        if r is None:
            again = (await prompt("  again? [Y/n] ")).strip().lower()
            if again == "n":
                return "s"
            continue
        return (r[0], round(truth * 1000), r[1])


def build_table(points):
    """Points (counts, mA) -> table: merged, rising, at most TABLE_MAX"""
    pts = sorted(points)
    merged = []
    for c, ma in pts:
        if merged and abs(merged[-1][0] - c) < 0.15:
            pc, pm, k = merged[-1]
            merged[-1] = ((pc * k + c) / (k + 1), (pm * k + ma) / (k + 1), k + 1)
        else:
            merged.append((c, ma, 1))
    tab = [(round(c * 10), round(ma)) for c, ma, _ in merged]
    # mA must rise with the counts: drop the points that break it
    rising = []
    for p in tab:
        while rising and (p[1] <= rising[-1][1] or p[0] <= rising[-1][0]):
            print(f"  dropped {rising[-1][0] / 10:.1f} counts = {rising[-1][1]} mA: doesn't rise")
            rising.pop()
        rising.append(p)
    # Too many: drop the inner point whose removal costs the least
    while len(rising) > TABLE_MAX:
        best, cost = None, None
        for i in range(1, len(rising) - 1):
            (x0, y0), (x1, y1), (x2, y2) = rising[i - 1], rising[i], rising[i + 1]
            e = abs(y0 + (y2 - y0) * (x1 - x0) / (x2 - x0) - y1)
            if cost is None or e < cost:
                best, cost = i, e
        rising.pop(best)
    return rising


def fit_slope(tab):
    """mA per count of the least-squares line, as the firmware's fit()"""
    n = len(tab)
    sx = sum(x for x, _ in tab)
    sy = sum(y for _, y in tab)
    sxx = sum(x * x for x, _ in tab)
    sxy = sum(x * y for x, y in tab)
    den = n * sxx - sx * sx
    return (n * sxy - sx * sy) / den * 10 if den else 0.0


def lookup(tab, counts):
    """As the firmware: linear inside, the fitted slope past the ends"""
    x = counts * 10
    slope = fit_slope(tab) / 10
    if x <= tab[0][0]:
        return max(0, tab[0][1] - slope * (tab[0][0] - x))
    if x >= tab[-1][0]:
        return max(0, tab[-1][1] + slope * (x - tab[-1][0]))
    i = 0
    while x > tab[i + 1][0]:
        i += 1
    (x0, y0), (x1, y1) = tab[i], tab[i + 1]
    return y0 + (y1 - y0) * (x - x0) / (x1 - x0)


async def run(args):
    target = await find(args)
    async with BleakClient(target) as client:
        link = Link(client)
        await client.start_notify(CHAR, lambda _, d: link.feed(d))
        await link.send("quiet")
        await asyncio.sleep(0.5)
        m = await link.ask("cal", r"current factors: charge (\d+), discharge (\d+)")
        print(f"-- connected to {client.address}; factors now: charge {m[1]}, discharge {m[2]}")
        await link.ask("cal table", r"discharge:[\s\S]*factory \(flash\)[^\n]*\n")
        await asyncio.sleep(0.5)	# the points, if any, after it
        print(link.text.strip())

        points = []
        if args.load:
            points = [tuple(p) for p in json.load(open(args.load))["points"]]
            print(f"\n{len(points)} points from {args.load}")
        if args.start is not None:
            print(f"\nWalk, {args.dir}: {args.start:g} .. {args.end:g} A by {args.step:g} A")
            a = args.start
            while a <= args.end + 1e-9:
                r = await take(link, args, a)
                if r == "q":
                    break
                if r != "s":
                    points.append(r)
                a = round(a + args.step, 6)

        print("\nExtra points: the current you set, in A (empty line or q: done)")
        while True:
            s = (await prompt("Set to (A): ")).strip()
            if not s or s == "q":
                break
            try:
                set_a = float(s)
            except ValueError:
                print("  a number in A")
                continue
            r = await take(link, args, set_a)
            if r not in ("s", "q"):
                points.append(r)

        if args.save:
            with open(args.save, "w") as f:
                json.dump({"dir": args.dir, "points": [list(p) for p in points]}, f, indent=1)
            print(f"{len(points)} points saved to {args.save}")
        if len(points) < 2:
            sys.exit("Fewer than 2 points: nothing to write")

        tab = build_table([(c, ma) for c, ma, _ in points])
        if len(tab) < 2:
            sys.exit("Fewer than 2 usable points: nothing to write")
        print(f"\nTable ({args.dir}, {len(tab)} points):")
        for c10, ma in tab:
            print(f"  {c10 / 10:7.1f} counts = {ma:6d} mA")
        slope = fit_slope(tab)
        print(f"Past the ends: {slope:.2f} mA a count (line through all points)")
        print("\nPoints:      truth   before   table")
        for c, ma, old in sorted(points):
            t = lookup(tab, c)
            print(f"  {c:7.2f}  {ma:7d}  {old:7.0f}  {t:7.0f}   "
                  f"before {old - ma:+5.0f} mA ({(old - ma) / ma * 100:+5.1f} %), table {t - ma:+5.0f}")

        if args.dry_run:
            print("\n--dry-run: not written")
            return
        where = "the MCU flash, as the factory calibration" if args.factory else "the EEPROM (user table)"
        if (await prompt(f"\nWrite this table to {where}? [y/N] ")).strip().lower() != "y":
            print("Not written")
            return
        await link.ask(f"cal table {args.dir} clear", r"cleared")
        for c10, ma in tab:
            await link.ask(f"cal table {args.dir} add {c10} {ma}", r"added|refused[^\n]*")
            if "refused" in link.text:
                sys.exit(link.text.strip())
        op = "factory" if args.factory else "save"
        m = await link.ask(f"cal table {args.dir} {op}", r"\(in use\)|refused[^\n]*")
        await asyncio.sleep(1)	# the points after the header
        print(link.text.strip())


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-a", "--address", help="Bluetooth address")
    ap.add_argument("-n", "--name", help="advertised name")
    ap.add_argument("--scan", type=float, default=8, help="scan seconds")
    ap.add_argument("--dir", choices=("charge", "discharge"), default="charge")
    ap.add_argument("--start", type=float, help="walk from, A (no walk without it)")
    ap.add_argument("--end", type=float, help="walk to, A")
    ap.add_argument("--step", type=float, default=1.0, help="walk step, A (1)")
    ap.add_argument("--samples", type=int, default=8, help="aux readings per point (8)")
    ap.add_argument("--dry-run", action="store_true", help="don't write the table")
    ap.add_argument("--factory", action="store_true", help="write to the MCU flash (factory calibration)")
    ap.add_argument("--save", metavar="FILE", help="keep the points (JSON)")
    ap.add_argument("--load", metavar="FILE", help="start from saved points")
    args = ap.parse_args()
    if args.start is not None and (args.end is None or args.end < args.start or args.step <= 0):
        ap.error("--start needs --end >= start and --step > 0")
    try:
        asyncio.run(run(args))
    except (KeyboardInterrupt, EOFError):
        print()


if __name__ == "__main__":
    main()
