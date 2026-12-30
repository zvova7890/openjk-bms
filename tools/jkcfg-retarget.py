#!/usr/bin/env python3
"""Makes a JK app settings export (.jkcfg) importable on another board.

A .jkcfg is 600 bytes: the settings frame (55 AA EB 90 01, 300 bytes) and
the device info frame (55 AA EB 90 03, 300 bytes), as the BMS sent them.
On import the app sends them back, the device info first as type 07, then
0.8 s later the settings as type 04, and shows the BMS's answer.

The original firmware (V21.02 0x08003fac) takes the 07 only when its model
(frame bytes 6..21) and software version (30..37) equal its own exactly
(0x08006372), and the 04 only shortly after an accepted 07, with settings
that pass its own checks. A file exported from a board on another firmware
version is refused as a whole. This rewrites the version (and the model
and hardware version, if given) and fixes the frame's checksum; the
settings are untouched.

The iPhone app checks before it sends anything ("This parameter is not
applicable to the connected device"): the file's hardware and software
version apparently have to match the board's too (not verified), so give
--hw as well for it. The Android app (6.4.10) only wants a name with
.jkcfg and 600 bytes.

Of the device info, the original keeps only the Bluetooth password, the
settings password and the two user data fields from the file (0x08003f0c):
after an import the board's settings password is the old board's.

  jkcfg-retarget.py OLD.jkcfg --sw 21.02 [--hw 21F] [--model JK-B1A8S10P] [-o NEW.jkcfg]
  jkcfg-retarget.py OLD.jkcfg            # only shows what the file holds
"""
import argparse
import os
import sys

FRAME = 300


def text(f, a, n):
    return f[a:a + n].split(b"\0")[0].decode("latin1")


def field(value, n):
    b = value.encode("latin1")
    if len(b) >= n:
        sys.exit(f"'{value}': at most {n - 1} characters")
    return b.ljust(n, b"\0")


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("file")
    p.add_argument("--sw", help="the target board's software version, e.g. 21.02 (the app's device info)")
    p.add_argument("--model", help="the target's model, if it differs (the original refuses another model)")
    p.add_argument("--hw", help="the target's hardware version, e.g. 21F (the iPhone app compares it, "
                   "the firmware doesn't)")
    p.add_argument("-o", "--out", help="output file (default: next to the input, named for the version)")
    a = p.parse_args()

    d = bytearray(open(a.file, "rb").read())
    if len(d) != 2 * FRAME:
        sys.exit(f"{a.file}: {len(d)} bytes, a .jkcfg has {2 * FRAME}")
    frames = {d[i + 4]: i for i in (0, FRAME) if d[i:i + 4] == bytes.fromhex("55aaeb90")}
    if set(frames) != {1, 3}:
        sys.exit(f"{a.file}: not a settings and a device info frame")
    for i in frames.values():
        if sum(d[i:i + FRAME - 1]) & 0xff != d[i + FRAME - 1]:
            print(f"warning: frame {d[i + 4]:02x} has a wrong checksum; it gets a new one")
    di = frames[3]
    print(f"model {text(d, di + 6, 16)!r}, hw {text(d, di + 22, 8)!r}, sw {text(d, di + 30, 8)!r}, "
          f"name {text(d, di + 46, 16)!r}, serial {text(d, di + 86, 16)!r}")
    if not a.sw and not a.model and not a.hw:
        return

    if a.model:
        d[di + 6:di + 22] = field(a.model, 16)
    if a.sw:
        d[di + 30:di + 38] = field(a.sw, 8)
    if a.hw:
        d[di + 22:di + 30] = field(a.hw, 8)
    for i in frames.values():
        d[i + FRAME - 1] = sum(d[i:i + FRAME - 1]) & 0xff

    out = a.out
    if not out:
        base, ext = os.path.splitext(a.file)
        out = f"{base}-for-{'-'.join(x for x in (a.hw, a.sw, a.model) if x)}{ext or '.jkcfg'}"
    with open(out, "wb") as f:
        f.write(d)
    print(f"{out}: model {text(d, di + 6, 16)!r}, hw {text(d, di + 22, 8)!r}, sw {text(d, di + 30, 8)!r}")


if __name__ == "__main__":
    main()
