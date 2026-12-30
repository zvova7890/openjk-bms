"""tools/jk-info-save.py: saves the device info and settings, writes nothing"""

import json
import os
import stat
import subprocess
import sys

from conftest import EEPROM, ROOT


def info_save(b, base):
    """The tool on the board's Bluetooth UART, instead of the test's reader"""
    b.running = False
    b.reader.join()
    return subprocess.run([sys.executable, os.path.join(ROOT, "tools/jk-info-save.py"), "--port",
                           os.ttyname(b.fd), "-o", base], capture_output=True, text=True, timeout=60)


def test_info_save(board, tmp_path):
    ee = open(EEPROM, "rb").read()
    name = ee[0x14e:0x15e].split(b"\0")[0].decode()
    b = board()
    b.wait(3)
    base = str(tmp_path / "bms")
    r = info_save(b, base)
    assert r.returncode == 0, r.stdout + r.stderr
    d = json.load(open(base + ".json"))
    assert d["device"]["name"] == name and d["device"]["custom_firmware"]
    assert d["settings"]["3"] == int.from_bytes(ee[1 + 3 * 4:5 + 3 * 4], "little")
    cfg = open(base + ".jkcfg", "rb").read()
    assert len(cfg) == 600 and cfg[4] == 1 and cfg[304] == 3
    assert stat.S_IMODE(os.stat(base + ".json").st_mode) == 0o600
    # The names, passwords and settings in the EEPROM as before
    now = open(b.eeprom, "rb").read()
    assert now[0x14e:0x24a] == ee[0x14e:0x24a] and now[:0x125] == ee[:0x125]
    # Never over an existing file
    r = info_save(b, base)
    assert r.returncode and "exists" in r.stderr
