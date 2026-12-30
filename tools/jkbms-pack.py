#!/usr/bin/env python3
"""
Packs an application image (.bin, linked at 0x08002000) into a JK BMS
firmware update file (*.jkbms), as JK-BMS-MONITOR reads it. The inverse of
jkbms-unpack.py. Flashing this firmware over the stock bootloader is not
supported (docs/update.md).

    ./jkbms-pack.py ../firmware/jk-bms.bin            # -> .jkbms next to it
    ./jkbms-pack.py image.bin -o out.jkbms
    ./jkbms-pack.py image.bin --key A39F...           # another key
    ./jkbms-pack.py unpacked.bin --no-trailer         # already has the trailer

Format: a u32 little-endian length of the image, then the image as a zlib
stream; AES-256-CBC, IV all zero, PKCS#7, the 32 character ASCII key below.

What the monitor wants in the image:
  - the firmware-info header at 0x200, as this project's firmware has it:
    version [16] ("15.41"), build date [32], build time [32], model [16],
    u32 type id;
  - a 12-byte trailer: i64 build time in ms since the epoch, i32 hours of
    validity (0 = never expires). Added here (now, 0 hours); an unpacked
    file already has one: --no-trailer.
"""

import argparse
import struct
import sys
import time
import zlib
from pathlib import Path

from cryptography.hazmat.primitives import padding
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

DEFAULT_KEY = "A39FF3F613F94FDD957EC22EF642ADA9"


def pack(image: bytes, key: str, level: int = 9) -> bytes:
    plain = struct.pack("<I", len(image)) + zlib.compress(image, level)

    pad = padding.PKCS7(128).padder()
    plain = pad.update(plain) + pad.finalize()

    enc = Cipher(algorithms.AES(key.encode("ascii")), modes.CBC(bytes(16))).encryptor()
    return enc.update(plain) + enc.finalize()


def trailer(ms: int | None = None, hours: int = 0) -> bytes:
    """The 12 bytes the monitor expects at the end of the image"""
    if ms is None:
        ms = int(time.time() * 1000)
    return struct.pack("<qi", ms, hours)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("file", type=Path, help="raw image (.bin)")
    ap.add_argument("-o", "--output", type=Path, help="default: input with .jkbms")
    ap.add_argument("--key", default=DEFAULT_KEY, help="32 character key string")
    ap.add_argument("--no-trailer", action="store_true",
                    help="the image already ends with the 12-byte trailer")
    args = ap.parse_args()

    image = args.file.read_bytes()
    if len(image) < 0x260:
        sys.exit(f"{args.file}: {len(image)} bytes, the monitor needs at least 0x260 (header)")
    if not args.no_trailer:
        image += trailer()
    packed = pack(image, args.key)

    out = args.output or args.file.with_suffix(".jkbms")
    out.write_bytes(packed)
    print(f"{out}: {len(packed)} bytes from {len(image)} ({args.file.name})")


if __name__ == "__main__":
    main()
