#!/usr/bin/env python3
"""
Unpacks a JK BMS firmware update file (*.jkbms) into the raw image, linked
at 0x08002000 (an 8 KB bootloader sits before it). The inverse of
jkbms-pack.py, which describes the format; also shows what a packed file
holds.

    ./jkbms-unpack.py in.jkbms                # -> .bin next to it
    ./jkbms-unpack.py in.jkbms -o out.bin
    ./jkbms-unpack.py in.jkbms --key A39F...  # another key
"""

import argparse
import re
import struct
import sys
import zlib
from pathlib import Path

from cryptography.hazmat.primitives import padding
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

DEFAULT_KEY = "A39FF3F613F94FDD957EC22EF642ADA9"
LOAD_ADDRESS = 0x08002000


def unpack(data: bytes, key: str) -> bytes:
    if len(data) % 16:
        raise ValueError(f"size {len(data)} is not a multiple of the AES block size")

    dec = Cipher(algorithms.AES(key.encode("ascii")), modes.CBC(bytes(16))).decryptor()
    plain = dec.update(data) + dec.finalize()

    unpad = padding.PKCS7(128).unpadder()
    try:
        plain = unpad.update(plain) + unpad.finalize()
    except ValueError:
        raise ValueError("bad padding after decryption: wrong key?") from None

    size = struct.unpack("<I", plain[:4])[0]
    try:
        image = zlib.decompress(plain[4:])
    except zlib.error as e:
        raise ValueError(f"zlib: {e} (wrong key or another format)") from None
    if len(image) != size:
        raise ValueError(f"unpacked {len(image)} bytes, header says {size}")
    return image


def describe(image: bytes):
    sp, reset = struct.unpack("<II", image[:8])
    print(f"  initial SP {sp:#010x}, reset {reset:#010x}, "
          f"image {LOAD_ADDRESS:#010x}..{LOAD_ADDRESS + len(image) - 1:#010x}")
    if not LOAD_ADDRESS <= reset & ~1 < LOAD_ADDRESS + len(image):
        print("  warning: reset vector outside the image, load address may differ")
    for s in sorted({m.decode() for m in re.findall(rb"JK_[A-Z0-9]{6,}", image)}):
        print(f"  model {s}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("file", type=Path)
    ap.add_argument("-o", "--output", type=Path, help="default: input with .bin")
    ap.add_argument("--key", default=DEFAULT_KEY, help="32 character key string")
    args = ap.parse_args()

    try:
        image = unpack(args.file.read_bytes(), args.key)
    except ValueError as e:
        sys.exit(f"{args.file}: {e}")

    out = args.output or args.file.with_suffix(".bin")
    out.write_bytes(image)
    print(f"{out}: {len(image)} bytes")
    describe(image)


if __name__ == "__main__":
    main()
