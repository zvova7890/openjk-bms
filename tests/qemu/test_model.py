"""Images for another model than the board: tools/ble-update.py stops before
anything is written, unless --force"""

import os
import subprocess
import sys

from conftest import EEPROM, MODEL, ROOT

NAMES = {"JK_B1A8S10P": b"JK-B1A8S10P", "JK_BD4A8S4P": b"JK_BD4A8S4P"}
OTHER = next(m for m in NAMES if m != MODEL)


def own_eeprom(tmp_path):
    """The device info names the board from its EEPROM: the tests' one, with this model"""
    d = bytearray(open(EEPROM, "rb").read())
    assert d[0x126:0x131] == b"JK_BD4A8S4P"
    d[0x126:0x131] = NAMES[MODEL]
    p = tmp_path / "eeprom-model.bin"
    p.write_bytes(d)
    return str(p)


def update(b, *args):
    """tools/ble-update.py on the board's Bluetooth UART, instead of the test's reader"""
    b.running = False
    b.reader.join()
    r = subprocess.run([sys.executable, os.path.join(ROOT, "tools/ble-update.py"), "--port", os.ttyname(b.fd),
                        *args], capture_output=True, text=True, timeout=90)
    return r.returncode, r.stdout + r.stderr


def test_update_compares_models(board, tmp_path):
    img = open(os.path.join(ROOT, "firmware/jk-bms.bin"), "rb").read()
    other = img[:0x250] + NAMES[OTHER].ljust(16, b"\0") + img[0x260:]
    (tmp_path / "other.bin").write_bytes(other)
    b = board(eeprom=own_eeprom(tmp_path))
    b.wait(3)
    before = b.flash_bytes()
    code, out = update(b, str(tmp_path / "other.bin"))
    assert code and "STOP: the board is a " + NAMES[MODEL].decode() in out, out
    assert "asking the firmware" not in out and b.flash_bytes() == before	# not even reset

    code, out = update(b, "--force", str(tmp_path / "other.bin"))
    assert code == 0 and "STOP" not in out, out
    assert b.flash_bytes()[0x2000:0x2000 + len(other)] == other


def test_update_same_model(board, tmp_path):
    b = board(eeprom=own_eeprom(tmp_path))
    b.wait(3)
    code, out = update(b, os.path.join(ROOT, "firmware/jk-bms.bin"))
    assert code == 0 and "as the image" in out, out
