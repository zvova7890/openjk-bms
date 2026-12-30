"""
Scenarios on the JK_BD4A8S4P board in QEMU (tools/jkqemu.py): the firmware
(make -C firmware; make -C bootloader) and the jk-bd4a8s4p machine
(docs/qemu.md). Run from the repository:

    pytest tests/qemu              # about two minutes: time runs as on the board
    pytest tests/qemu -k short     # one
    JKQEMU_KEEP=1 ...              # keep each run's EEPROM file (/tmp/jkqemu-*)

EEPROM: backup/eeprom-2026-11-30.bin, copied (4 cells, switches off,
OVP 4200, UVP 2820, balance trigger 5, start 3960, SCP recovery 5 s).
"""
import os
import re
import sys

import pytest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))

import jkqemu  # noqa: E402

EEPROM = os.path.join(ROOT, "backup/eeprom-2026-11-30.bin")
VDDA = 2992			# the analog supply that EEPROM's vref calibration (2.9917 V) is


def _model(what="firmware"):
    try:
        with open(os.path.join(ROOT, what, "bin/model")) as f:
            return f.read().split()[0]
    except (OSError, IndexError):
        return ""


def _mcu(what):
    try:
        with open(os.path.join(ROOT, what, "bin/model")) as f:
            return re.search(r"MCU=(\S+)", f.read()).group(1)
    except (OSError, AttributeError):
        return ""


MODEL = _model()		# what firmware/ is built for
_boot = _model("bootloader")
if MODEL and _boot and MODEL != _boot:
    pytest.exit(f"firmware/ is built for {MODEL}, bootloader/ for {_boot}: "
                f"make -C bootloader MODEL={MODEL}", returncode=4)
if _mcu("firmware") != _mcu("bootloader"):
    pytest.exit(f"firmware/ is built for {_mcu('firmware')}, bootloader/ for {_mcu('bootloader')}: "
                f"make -C bootloader MODEL={MODEL} MCU={_mcu('firmware')}", returncode=4)
# The 100 A build: that EEPROM's vref is out of its range (2.35..2.55 V),
# the firmware takes 2.447 V; the board model's VDDA follows. Images
# (image=, the stock ones): VDDA
VDDA_OURS = 2447 if MODEL == "JK_B1A8S10P" else VDDA


def need(path, what):
    if not os.path.exists(path):
        pytest.skip(f"{what}: no {os.path.relpath(path, ROOT)}")


@pytest.fixture
def board():
    """board(**props): a started Board with this firmware and EEPROM, stopped at
    the test's end"""
    try:
        jkqemu.find_qemu()
    except FileNotFoundError as e:
        pytest.skip(str(e))
    need(os.path.join(ROOT, "firmware/jk-bms.bin"), "firmware")
    need(os.path.join(ROOT, "bootloader/bootloader.bin"), "bootloader")
    need(EEPROM, "EEPROM")
    started = []

    def make(**props):
        props.setdefault("eeprom", EEPROM)
        props.setdefault("vdda_mv", VDDA if props.get("image") else VDDA_OURS)
        props.setdefault("cells", 3300)
        b = jkqemu.Board(**props)
        b.start()
        started.append(b)
        return b
    yield make
    for b in started:
        b.stop()
