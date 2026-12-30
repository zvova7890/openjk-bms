#!/usr/bin/env python3
"""
Wraps a raw flash image into an ELF, so it can be flashed with the Black
Magic Probe (gdb `load`) like the firmware's own .elf.

One PT_LOAD segment and one .text section at the given address; the entry
point is the image's reset vector when it starts with a vector table.

    ./bin2elf.py image.bin                       # 0x08002000 -> image.elf
    ./bin2elf.py full-flash.bin -a 0x08000000    # whole flash, bootloader too
    ./bin2elf.py image.bin -o out.elf

Flash it (no readback check):

    arm-none-eabi-gdb -nx -batch -ex 'target extended-remote /dev/ttyACM0' \\
        -ex 'monitor swdp_scan' -ex 'attach 1' -ex load -ex kill image.elf
"""

import argparse
import struct
from pathlib import Path


def make_elf(data: bytes, addr: int) -> bytes:
    """ELF32 little-endian ARM executable holding data at addr"""
    entry = addr
    if len(data) >= 8:
        sp, reset = struct.unpack("<II", data[:8])
        if 0x20000000 <= sp <= 0x20020000 and addr <= reset < addr + len(data):
            entry = reset

    ehsize, phsize, shsize = 52, 32, 40
    text_off = 0x100                       # after the headers, aligned
    shstr = b"\0.text\0.shstrtab\0"
    shstr_off = text_off + len(data)
    sh_off = (shstr_off + len(shstr) + 3) & ~3

    ehdr = struct.pack("<4s5B7xHHIIIIIHHHHHH",
                       b"\x7fELF", 1, 1, 1, 0, 0,  # 32-bit, LE, version 1, SysV
                       2, 40, 1,                   # ET_EXEC, EM_ARM, EV_CURRENT
                       entry, ehsize, sh_off,
                       0x05000200,                 # EABI v5, soft float
                       ehsize, phsize, 1, shsize, 3, 2)
    phdr = struct.pack("<8I", 1, text_off, addr, addr, len(data), len(data),
                       5, 4)                       # PT_LOAD, R+X, align 4
    null = bytes(shsize)
    text = struct.pack("<10I", 1, 1, 6, addr, text_off, len(data), 0, 0, 4, 0)  # PROGBITS, AX
    strt = struct.pack("<10I", 7, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0)

    out = bytearray(ehdr + phdr)
    out += bytes(text_off - len(out))
    out += data + shstr
    out += bytes(sh_off - len(out))
    out += null + text + strt
    return bytes(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", type=Path)
    ap.add_argument("-a", "--address", type=lambda s: int(s, 0), default=0x08002000,
                    help="load address (default 0x08002000, the application)")
    ap.add_argument("-o", "--output", type=Path)
    args = ap.parse_args()
    out = args.output or args.image.with_suffix(".elf")
    data = args.image.read_bytes()
    out.write_bytes(make_elf(data, args.address))
    print(f"{out}: {len(data)} bytes at 0x{args.address:08x}")


if __name__ == "__main__":
    main()
