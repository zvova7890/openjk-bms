"""The firmware on the emulated board: measurement, EEPROM, protection,
balancer, power. Times are virtual seconds (QEMU's clock)"""
import re
import shutil
import struct

import pytest

from conftest import MODEL

ALARM_WIRE = 1 << 0
ALARM_OVP = 1 << 4
ALARM_NO_AUX = 1 << 10
ALARM_UVP = 1 << 11


def switches_on(b):
    """Charge and discharge switches on (settings 28 / 29), MOSFETs follow"""
    b.console("charge on")
    b.console("discharge on")
    b.until(lambda: b.charge_on() and b.discharge_on(), 5)


def test_cells_measured(board):
    mv = [3301, 3312, 3289, 3350, 3300, 3300, 3300, 3300]
    b = board(cells=mv)
    b.wait(3)
    info = b.cell_info()
    for n in range(4):					# the EEPROM's cell count
        assert abs(info["cells"][n] - mv[n]) <= 2, info["cells"][:4]
    assert info["max_cell"] == 3 and info["min_cell"] == 2
    assert abs(info["pack_mv"] - sum(mv[:4])) <= 8


def test_cells_follow_changes(board):
    b = board()
    b.wait(3)
    b.set(cell1=3500)
    b.wait(3)
    assert abs(b.cell_info()["cells"][1] - 3500) <= 2


def test_wire_resistance(board):
    """The power-up wire scan measures each cell's path under the balancer,
    in JK's units: drop / its balance "mA" / 4 (docs/protocol.md)"""
    b = board(wire_mohm2=400)
    b.wait(3)
    b.until(lambda: "wire: done" in b.console("wire"), 10)
    info = b.cell_info()
    w = info["wire_mohm"][:4]
    at = re.search(r"at (\d+) mA \(PA6 (\d+) mV\)", b.console("wire"))
    jk_ma = int(at[2]) * 1000 / (510 if MODEL == "JK_B1A8S10P" else 1000)
    unit = int(at[1]) / jk_ma / 4
    assert all(abs(w[n] - 150 * unit) <= 15 * unit + 1 for n in (0, 1, 3)), (w, unit)
    assert abs(w[2] - 400 * unit) <= 30 * unit + 1, (w, unit)
    assert not info["alarms"] & ALARM_WIRE


def test_eeprom_persists(board, tmp_path):
    b = board()
    b.wait(2)			# about when the module naming asks: the console still answers
    assert "= 12" in b.console("eeprom set 5 12") + b.console("eeprom get 5")
    saved = tmp_path / "ee.bin"
    shutil.copyfile(b.eeprom, saved)
    b.stop()
    b = board(eeprom=str(saved))
    b.wait(2)
    assert "= 12" in b.console("eeprom get 5")


def test_soc_total_and_remaining(board, tmp_path):
    """soc total / soc remaining: the counters copied from another BMS, in
    frame 02 (cycles, cycle capacity, SOC, remaining) and kept over a restart"""
    def soc_fields(b):
        f = b.cell_info()["raw"]
        u32 = lambda o: int.from_bytes(f[o:o + 4], "little")
        return f[173], u32(174), u32(178), u32(182), u32(186)

    b = board()
    b.wait(3)
    nominal = soc_fields(b)[2]
    assert nominal
    assert "1927300 mAh" in b.console("soc total 1927.3")
    assert "of %d mAh" % nominal in b.console("soc remaining 50%")
    assert "usage" not in b.console("soc remaining 12.3456").lower()	# 4 decimals: refused
    b.wait(2)
    pct, rem, _, cycles, total = soc_fields(b)
    assert total == 1927300 and cycles == 1927300 // nominal
    assert pct in (49, 50) and abs(rem - nominal // 2) <= nominal // 100
    out = b.console("soc")
    assert "discharged in all 1927300 mAh" in out

    assert "of %d mAh" % nominal in b.console("soc remaining 99999")	# at most full
    b.wait(2)
    # at most full; without the cells full it counts on from 99 % (as always)
    assert nominal * 99 // 100 - 2 <= soc_fields(b)[1] <= nominal
    assert "soc remaining <Ah>" in b.console("soc remaining x")

    saved = tmp_path / "ee.bin"
    b.console("soc remaining %d.%03d" % divmod(nominal * 3 // 4, 1000))
    b.wait(2)
    shutil.copyfile(b.eeprom, saved)
    b.stop()
    b = board(eeprom=str(saved))
    b.wait(3)
    pct, rem, _, cycles, total = soc_fields(b)
    assert total == 1927300 and abs(rem - nominal * 3 // 4) <= nominal // 1000


def test_soc_rounds_at_charge_limit(board):
    """The SOC % is rounded: a limit of 80 % stops at 80.0 % and still reads
    80 % once discharging; under 79.5 % it's 79"""
    b = board(cells=3300, load_ma=30000)
    b.wait(3)
    soc = lambda: b.cell_info()["raw"][173]
    nominal = int.from_bytes(b.cell_info()["raw"][178:182], "little")
    b.console("soc remaining 70%")		# switched on over the limit it would go to full
    b.wait(2)
    b.console("prot limit 80 60")
    switches_on(b)
    start = nominal * 80 // 100 - 40			# 40 mAh short: ~5 s at 30 A
    b.console("soc remaining %d.%03d" % divmod(start, 1000))
    b.wait(1.5)
    assert soc() == 80 and b.charge_on()		# 79.9..: rounded, not at the limit yet
    b.until(lambda: not b.charge_on(), 20)
    assert int.from_bytes(b.cell_info()["raw"][174:178], "little") >= nominal * 80 // 100 - 2
    b.set(load_ma=-10000)
    b.wait(10)					# ~28 mAh: past what it charged over the limit
    assert int.from_bytes(b.cell_info()["raw"][174:178], "little") < nominal * 80 // 100
    assert soc() == 80
    b.console("soc remaining %d.%03d" % divmod(nominal * 794 // 1000, 1000))
    b.wait(2)
    assert soc() == 79


def test_settings_import(board):
    """The app's settings import (.jkcfg): the board's own export, the
    capacity changed, sent back as the app does (03 as 07, 0.8 s, 01 as 04);
    the cell info goes on afterwards"""
    def retype(f, t):
        f = bytearray(f)
        f[4] = t
        f[299] = sum(f[:299]) & 0xff
        return bytes(f)

    def acks(b):
        t, out, i = bytes(b.text), [], 0
        while (i := t.find(bytes.fromhex("aa5590ebc801"), i)) >= 0:
            out.append(t[i + 6])
            i += 6
        return out

    b = board()
    b.wait(2)
    b.cell_info()				# 0x97, 0x96: device info, settings
    dev = b.frame(0x03, after=0)
    sett = bytearray(b.frame(0x01, after=0))
    assert int.from_bytes(sett[130:134], "little") != 314000
    sett[130:134] = (314000).to_bytes(4, "little")	# word 31, capacity

    b.text.clear()
    b.write(retype(sett, 0x04))			# no device info before: refused
    b.wait(1)
    assert acks(b) == [0]
    other = bytearray(dev)
    other[6:22] = b"JK-B2A24S20P".ljust(16, b"\0")
    b.text.clear()
    b.write(retype(other, 0x07))			# another model: refused
    b.wait(1)
    assert acks(b) == [0]

    b.text.clear()
    b.write(retype(dev, 0x07))
    b.wait(0.8)
    b.write(retype(sett, 0x04))
    b.wait(2)
    assert acks(b) == [1, 1]
    n = len(b.frames)
    b.jk(0x96)
    f = b.frame(0x01, after=n)
    assert int.from_bytes(f[130:134], "little") == 314000
    assert b.frame(0x02, after=n)				# the stream goes on
    assert "JK: import: settings written" in b.console("log")


def test_aux_current_and_temps(board):
    b = board(temp0=312, temp4=455)
    b.wait(3)
    info = b.cell_info()
    assert info["temp1"] == pytest.approx(31.2, abs=0.15)
    assert info["mos_temp"] == pytest.approx(45.5, abs=0.15)
    assert not info["alarms"] & ALARM_NO_AUX


def test_discharge_current(board):
    b = board(load_ma=-3000)
    b.wait(2)
    assert b.get("flow-ma") == 0			# switches off: nothing flows
    switches_on(b)
    b.wait(2.5)
    assert b.get("flow-ma") == -3000
    assert b.cell_info()["current_ma"] == pytest.approx(-3000, abs=80)


def test_current_temperature_drift(board):
    """The current corrected by the MOS sensor (aux.cpp): 1000 ppm/K from
    25 C reads 2 % less at 45 C; 0 turns it off"""
    b = board(load_ma=-10000, temp4=250)
    b.wait(2)
    switches_on(b)
    assert "1000 ppm/K" in b.console("cal tempco 1000 25")
    b.wait(2.5)
    at_ref = b.cell_info()["current_ma"]		# the counts' own scale
    assert at_ref == pytest.approx(-10000, abs=300)
    b.set(temp4=450)
    b.wait(2.5)
    assert b.cell_info()["current_ma"] == pytest.approx(at_ref * 0.98, abs=5)
    b.console("cal tempco 0")
    b.wait(2.5)
    assert b.cell_info()["current_ma"] == at_ref


def test_no_aux_blocks_both(board):
    b = board()
    b.wait(2)
    switches_on(b)
    b.set(aux=False)
    b.until(lambda: not b.charge_on() and not b.discharge_on(), 6)
    assert b.cell_info()["alarms"] & ALARM_NO_AUX
    b.set(aux=True)
    b.until(lambda: b.charge_on() and b.discharge_on(), 6)


def test_short_circuit(board):
    """PB0 low: discharge off at once (interrupt), back after the SCP
    recovery (setting 17: 5 s) once the comparator is high again"""
    b = board(load_ma=-5000)
    b.wait(2)
    switches_on(b)
    b.set(short_ok=False)
    t = b.vclock()
    b.until(lambda: not b.discharge_on(), 0.05)
    b.set(short_ok=True)
    b.until(lambda: b.discharge_on(), 10)
    assert b.vclock() - t >= 4.5


def test_short_circuit_delay_under_1ms(board):
    """SCP delay 5 us (the 100 A board's EEPROM): the interrupt trips by
    itself. It used to call a FreeRTOS ...FromISR function above
    configMAX_SYSCALL_INTERRUPT_PRIORITY: an assert, the MCU stopped"""
    b = board(load_ma=-5000)
    b.wait(2)
    b.console("eeprom set 32 5")
    switches_on(b)					# reloads the settings
    b.set(short_ok=False)
    b.until(lambda: not b.discharge_on(), 0.05)
    b.set(short_ok=True)
    b.until(lambda: b.discharge_on(), 10)
    log = b.console("log", quiet=0.5)
    assert "short circuit SET" in log
    assert log.count("JK BMS firmware") == 1		# no reset in between


def test_cell_ovp(board):
    b = board(load_ma=2000)				# a charger
    b.wait(2)
    switches_on(b)
    b.set(cell2=4230)					# OVP 4200
    b.until(lambda: not b.charge_on(), 5)
    assert b.cell_info()["alarms"] & ALARM_OVP
    assert b.discharge_on()
    b.set(cell2=4100)					# under the recovery, 4170
    b.until(lambda: b.charge_on(), 10)


def test_cell_uvp(board):
    b = board(load_ma=-2000)
    b.wait(2)
    switches_on(b)
    b.set(cell0=2800)					# UVP 2820
    b.until(lambda: not b.discharge_on(), 5)
    assert b.cell_info()["alarms"] & ALARM_UVP
    assert b.charge_on()


def test_charging_raises_cells(board):
    """The pack model: 2 A for 10 s (5.6 mAh) at 1000 mV/Ah: ~5.6 mV"""
    b = board(load_ma=2000, mv_per_ah=1000)
    b.wait(2)
    switches_on(b)
    before = b.get("cell0")
    b.wait(10)
    assert 4 <= b.get("cell0") - before <= 7


def test_balancer_draws_from_highest(board):
    b = board(cells=[3980, 3980, 4010, 3980, 3300, 3300, 3300, 3300])
    b.wait(3)
    b.until(lambda: "wire: done" in b.console("wire"), 10)	# its draws count too
    before = [b.get(f"bal-uas{n}") for n in range(4)]
    b.console("eeprom set 30 1")			# balancer switch (start 3960)
    b.until(lambda: b.get("bal-uas2") - before[2] < -200000, 30)	# 200 mAs out
    for n in (0, 1, 3):
        assert b.get(f"bal-uas{n}") >= before[n]	# pushed into, if anything
    # Frame 02 (extension, 282 / 283): which cells, from 1, while it works
    seen = []
    b.until(lambda: seen.append(b.cell_info()) or seen[-1]["balance_state"], 10)
    info = seen[-1]
    assert info["balance_draw"] == 3 and info["balance_push"] in (1, 2, 4)	# 4 cells set


def test_balancer_pwm_frequency(board):
    """bal freq: draw and push PWM frequencies until reboot, the timers'
    periods follow, and balancing goes on"""
    b = board(cells=[3980, 3980, 4010, 3980, 3300, 3300, 3300, 3300],
              icount="shift=4,sleep=off")
    b.wait(3)
    b.until(lambda: "wire: done" in b.console("wire"), 10)

    def arr(addr):
        out = b.qmp.cmd("human-monitor-command", **{"command-line": f"xp /1wx {addr:#x}"})
        return int(out.split(":")[1].split()[0], 16)
    push = 300 if MODEL == "JK_B1A8S10P" else 120		# the board's default (board.h)
    assert arr(0x4000042c) == 239 and arr(0x40012c2c) == 72000 // push - 1	# TIM3, TIM1 ARR
    assert f"PWM draw 300 kHz, push {push} kHz (board default; the original: 300 / 120)" in b.console("bal freq")
    usage = b.console("bal freq push 5", quiet=0.5)	# out of range: the usage
    assert "bal freq [draw <kHz 50..600> | push <kHz 10..600>]" in usage
    assert "bal idle <mA 100..50000>" in usage
    out = b.console("bal freq push 100")
    assert "push 100 kHz (bal freq, until reboot)" in out
    b.console("bal freq draw 150")
    assert arr(0x4000042c) == 479 and arr(0x40012c2c) == 719
    b.console("eeprom set 30 1")			# balancer switch
    status = []
    b.until(lambda: status.append(b.console("bal", quiet=0.5)) or "empty 1" in status[-1], 60)
    assert "PWM draw 150 kHz, push 100 kHz" in status[-1] and "faults 0" in status[-1]


def test_balancer_draws_in_pieces(board):
    """A draw ends at the piece (bal piece, adaptive) before the capacitor
    is full, then the push to empty, then the next; the settings are kept
    in the EEPROM and checked"""
    b = board(cells=[3980, 3980, 4010, 3980, 3300, 3300, 3300, 3300])
    b.wait(3)
    b.until(lambda: "wire: done" in b.console("wire"), 10)
    assert "piece 4.0 As (start); start 4.0 As, min 1.0 As, double under 25 %, max full" \
        in b.console("bal piece")			# the defaults
    assert "needs min <= start" in b.console("bal piece min 5")	# min over start: refused
    assert "max 3.0 As" not in b.console("bal piece max 3")	# max under start: refused too
    b.console("bal piece start 2.5")
    assert "piece 2.5 As (start); start 2.5 As" in b.console("bal piece")
    assert b.eeprom_bytes()[0x3e8:0x3ea] == bytes([0x5a, 25])	# the record: start 2.5 As
    b.console("eeprom set 30 1")			# balancer switch
    status = []
    b.until(lambda: status.append(b.console("bal", quiet=0.5)) or "empty 1" in status[-1], 60)
    assert "pieces 1" in status[-1] and "full 0" in status[-1]
    assert "capacitor full" not in b.console("log", quiet=0.5)


@pytest.mark.parametrize("cells, most", [(4, 80), (8, 130)])
def test_balancer_pause_between_slices(board, cells, most):
    """The converter is off between 1 s slices for one round of the cells,
    the protection's, not for a second one of the balancer's own"""
    b = board(cells=[3300, 3300, 3360, 3300, 3300, 3300, 3300, 3300])
    b.wait(3)
    b.until(lambda: "wire: done" in b.console("wire"), 20)
    for id, v in (27, cells), (33, 3000), (30, 1):	# cell count, start voltage, switch
        b.console(f"eeprom set {id} {v}")
    on = lambda: b.get("outputs", path="/machine/board/sr") >> 8 & 1
    # Balancing, not the wire scan the new cell count brings
    b.until(lambda: b.cell_info()["balance_state"] and on(), 40)
    b.wait(1.5)
    offs, since, end = [], None, b.vclock() + 9
    while (t := b.vclock()) < end:
        if not on():
            since = since or t
        elif since:
            offs.append((t - since) * 1000)
            since = None
    offs.sort()
    assert len(offs) >= 5 and 20 < offs[len(offs) // 2] < most, offs


def test_poweroff_ends(board):
    """Releasing the power hold switches the board off: QEMU ends"""
    b = board()
    b.wait(2)
    b.write("poweroff\r")
    b.p.wait(10)
    assert not b.alive()


# -- protocol extensions (docs/protocol.md, "Extensions") --------------------

ACK = b"\xaa\x55\x90\xeb\xc8\x01"


def acks_now(b):
    """How many acknowledgements USART2 has sent so far (text and the
    bytes not yet sorted: one moves from buf into text later)"""
    with b.lock:
        return (bytes(b.text) + bytes(b.buf)).count(ACK)


def ack_after(b, before, timeout=3):
    """The result of the first acknowledgement after the `before` ones
    (acks_now() taken before sending)"""
    found = []

    def got():
        with b.lock:
            t = bytes(b.text) + bytes(b.buf)
        i = -1
        for _ in range(before + 1):
            i = t.find(ACK, i + 1)
            if i < 0:
                return False
        if len(t) > i + 6:
            found.append(t[i + 6])
            return True
        return False
    b.until(got, timeout)
    return found[0]


def ext(b, code, value=0, item=0):
    before = acks_now(b)
    b.jk(code, data=struct.pack("<IB", value, item))
    return ack_after(b, before)


def test_ext_info_and_charge_limit(board):
    b = board(cells=3300)
    b.wait(3)
    before = acks_now(b)
    b.jk(0x97)
    f = b.frame(0x03, 3)
    assert f[206:214] == b"JKCUSTOM" and f[214] == 1 and f[215] & 1	# the marker
    assert ack_after(b, before) == 1	# its acknowledgement: after the frame gap
    n = len(b.frames)
    assert ext(b, 0xc0) == 1
    f = b.frame(0x10, 3, after=n)
    assert f[6:14] == b"JKCUSTOM" and f[14] == 1 and f[16] & 3 == 3	# charge limit, balance cells
    assert ext(b, 0xc2, 80 | 65 << 8, 1) == 1			# SOC 80 / 65
    assert ext(b, 0xc2, 80 | 80 << 8, 1) == 0			# lower not under
    assert ext(b, 0xc2, 0, 99) == 2				# unknown id
    n = len(b.frames)
    assert ext(b, 0xc1) == 1
    f = b.frame(0x11, 3, after=n)
    assert f[6:9] == bytes([1, 80, 65])
    assert ext(b, 0xc2, 4100 | 4000 << 16, 2) == 1		# highest cell
    n = len(b.frames)
    ext(b, 0xc1)
    f = b.frame(0x11, 3, after=n)
    assert f[6] == 2 and struct.unpack_from("<HHHH", f, 9) == (4100, 4000, 2000, 4500)
    assert "charge limit 4100 / 4000 mV" in b.console("status")


def cal_write(b, value, id, second=0):
    """0xC2 with a second value (u16 at 11): the ack's result"""
    c = bytearray(b"\xaa\x55\x90\xeb\xc2\x04") + struct.pack("<IBH", value, id, second)
    c += bytes(19 - len(c))
    n = acks_now(b)
    b.write(bytes(c) + bytes([sum(c) & 0xff]))
    return ack_after(b, n, 0xc2)


def cal_read(b):
    n = acks_now(b)
    b.jk(0xc3)
    f = b.frame(0x12, 3)
    assert ack_after(b, n) == 1		# or it's taken for the next write's
    pts = lambda d: [struct.unpack_from("<HI", f, 32 + d * 96 + k * 6) for k in range(f[10 + d])]
    return dict(share=f[6], src=(f[8], f[9]), charge=pts(0), discharge=pts(1), valid=f[12] & 1, flags=f[12] & 0x7e, builtin=bool(f[12] & 0x80),
                counts=struct.unpack_from("<2H", f, 14), ma=struct.unpack_from("<i", f, 18)[0],
                ratio=struct.unpack_from("<I", f, 26)[0])


def test_current_cal_tables(board):
    """Frame 0x12 and extension writes 6..12: a table is edited as a staged
    copy, in use from the save; copied or shared to the other direction at
    the board's ratio; back to the factor when off"""
    b = board(cells=3300, load_ma=4000)
    b.wait(4)
    b.jk(0x97)
    assert b.frame(0x03, 3)[215] & 8			# the capability
    switches_on(b)
    b.until(lambda: cal_read(b)["ma"] > 3000, 10)
    c = cal_read(b)
    k = c["ratio"] / 10000
    assert k == (2 if MODEL == "JK_B1A8S10P" else 1)
    assert c["src"] == (0, 0) and not c["charge"] and c["valid"] and abs(c["ma"] - 4000) < 120, c
    n = c["counts"][0]

    assert cal_write(b, 1000, 7, 100) == 0			# no edit begun
    assert cal_write(b, 0x100, 6) == 1				# charge, from empty
    assert cal_write(b, 5000, 7, n * 10) == 1
    assert cal_write(b, 0, 9) == 0				# one point: no table
    assert cal_write(b, 9000, 7, n * 20) == 1
    assert cal_write(b, 10000, 7, n * 20) == 1			# replaces it
    assert cal_read(b)["src"] == (0, 0)				# not saved: not in use
    assert cal_write(b, 1, 9) == 0				# discharge isn't being edited
    assert cal_write(b, 0, 9) == 1
    want = [(n * 10, 5000), (n * 20, 10000)]
    b.wait(1.5)
    c = cal_read(b)
    assert c["src"] == (2, 0) and c["charge"] == want and abs(c["ma"] - 5000) < 120, c

    assert cal_write(b, 0, 6) == 1				# edit: one more, one less
    assert cal_write(b, 20000, 7, n * 40) == 1
    assert cal_write(b, n * 20, 8) == 1
    assert cal_write(b, n * 20, 8) == 0				# gone already
    assert cal_write(b, 1, 7, n * 50) == 1			# falls: no table
    assert cal_write(b, 0, 9) == 0
    assert cal_write(b, n * 50, 8) == 1
    assert cal_write(b, 0, 9) == 1
    want = [(n * 10, 5000), (n * 40, 20000)]
    assert cal_read(b)["charge"] == want

    other = [(c10, int(ma * k)) for c10, ma in want]
    assert cal_write(b, 2, 11) == 0				# discharge has none to share
    assert cal_write(b, 1, 11) == 1				# the charge one for both
    c = cal_read(b)
    assert c["share"] == 1 and c["src"] == (2, 3) and c["discharge"] == other, c
    assert cal_write(b, 0, 11) == 1
    assert cal_read(b)["src"] == (2, 0)
    assert cal_write(b, 1, 12) == 1				# copied: its own from here
    assert cal_write(b, 0, 10) == 1				# charge back to the factor
    b.wait(1.5)
    c = cal_read(b)
    assert c["src"] == (0, 2) and c["discharge"] == other and abs(c["ma"] - 4000) < 120, c
    b.stop()


def test_factory_current_table(board, tmp_path):
    """A table in the flash's last page: in use after a restart, shared, and
    under a user one"""
    b = board(cells=3300)
    b.wait(3)
    for c in ("clear", "add 40 300", "add 260 2100", "factory"):
        out = b.console("cal table charge " + c)
        assert "refused" not in out, out
    flash = tmp_path / "f.bin"
    shutil.copyfile(b.flash, flash)
    b.stop()
    b = board(flash=str(flash), cells=3300)
    b.wait(3)
    c = cal_read(b)
    assert c["src"] == (1, 0) and c["charge"] == [(40, 300), (260, 2100)], c
    assert cal_write(b, 1, 11) == 1
    assert cal_read(b)["src"] == (1, 3)
    c = cal_read(b)
    assert c["flags"] == 0x48					# told: factory charge
    assert c["builtin"] == (MODEL == "JK_BD4A8S4P")
    assert cal_write(b, 0, 6) == 1 and cal_write(b, 0, 9) == 1	# the same points, saved as user
    c = cal_read(b)
    assert c["src"] == (2, 3) and c["flags"] == 0x4a		# under a user one: still told
    assert cal_write(b, 0, 10) == 1
    assert cal_read(b)["src"] == (1, 3)


def test_clock_sync_shows_in_cell_info(board):
    """0x6c (seconds since 2020-01-01, the app sends it on connect) comes
    back in frame 02's RTC counter (262), counting on"""
    b = board(cells=3300)
    b.wait(3)
    t = 344_000_000					# 2030-11-26
    b.jk(0x6c, t)
    b.wait(0.5)
    f = b.frame(0x02, 3) if b.cell_info() else None
    rtc = struct.unpack_from("<I", f, 262)[0]
    assert t <= rtc <= t + 5
    assert f[287 + 63 // 8] & 1 << (63 % 8)		# shown


def test_switch_change_resends_settings(board):
    """The app shows the charge switch from frame 01: a change it didn't
    make (charge limit, console) sends frame 01 again in the stream"""
    b = board(cells=3300)
    b.wait(3)
    b.cell_info()					# the stream on
    chg = lambda f: struct.unpack_from("<I", f, 6 + 28 * 4)[0]
    for cmd, want in (("charge on", 1), ("charge off", 0)):	# starts off here
        n = len(b.frames)
        b.console(cmd)
        assert chg(b.frame(0x01, 3, after=n)) == want


def test_balance_mode_idle_only(board):
    """Balance mode "idle" (0xC2 id 3): no balancing while charging; once the
    current stops, after the settle time (id 5) it balances"""
    b = board(cells=[3980, 3980, 4010, 3980, 3300, 3300, 3300, 3300], load_ma=2000,
              icount="shift=4,sleep=off")
    b.wait(3)
    b.until(lambda: "wire: done" in b.console("wire"), 10)
    assert ext(b, 0xc2, 2, 3) == 1				# idle only
    assert ext(b, 0xc2, 5, 5) == 1				# settle 5 s
    assert ext(b, 0xc2, 0, 3) == 0				# nothing allowed: refused
    assert ext(b, 0xc2, 99, 4) == 0				# under 100 mA: refused
    switches_on(b)						# charging 2 A
    b.console("eeprom set 30 1")			# balancer switch (start 3960)
    def ext_info():
        n = len(b.frames)
        assert ext(b, 0xc1) == 1
        return b.frame(0x11, 3, after=n)
    f = ext_info()
    assert f[18] == 2 and struct.unpack_from("<HH", f, 19) == (1000, 5)
    # The pack state follows the balancer's next slice (up to ~1 s)
    b.until(lambda: ext_info()[23] == 1, 5)			# charging
    before = b.get("bal-uas2")
    b.wait(10)
    assert b.get("bal-uas2") == before			# nothing drawn while charging
    assert "mode: not while charging" in b.console("bal")
    b.set(load_ma=0)
    b.until(lambda: "pack settling" in b.console("bal"), 5)
    b.until(lambda: b.get("bal-uas2") - before < -100000, 30)	# 100 mAs out


def ext_settings(b):
    n = len(b.frames)
    assert ext(b, 0xc1) == 1
    return b.frame(0x11, 3, after=n)


def test_balance_forced(board):
    """0xC2 id 13: balances with the switch off, under the start voltage and
    the trigger and in a pack state the mode forbids, until stopped; an OVP
    holds it back"""
    b = board(cells=[3500, 3500, 3508, 3500, 3300, 3300, 3300, 3300], load_ma=2000,
              icount="shift=4,sleep=off")
    b.wait(3)
    b.until(lambda: "wire: done" in b.console("wire"), 10)
    assert ext(b, 0xc2, 2, 3) == 1				# mode: idle only
    switches_on(b)						# charging 2 A
    b.console("eeprom set 5 50")				# trigger 50 mV
    before = b.get("bal-uas2")
    b.wait(12)
    f = ext_settings(b)
    assert f[24:27] == bytes([0, 0, 0]) and b.get("bal-uas2") == before
    assert ext(b, 0xc2, 2, 13) == 0				# 0 or 1
    assert ext(b, 0xc2, 1, 13) == 1
    b.until(lambda: b.get("bal-uas2") - before < -100000, 30)	# 100 mAs out
    assert ext_settings(b)[24:26] == bytes([1, 0])
    assert "Balance  forced: " in b.console("bal")
    assert ext(b, 0xc2, 0, 13) == 1
    assert ext_settings(b)[24:27] == bytes([0, 0, 2])		# stopped
    b.until(lambda: "switch off" in b.console("bal"), 5)
    after = b.get("bal-uas2")
    b.wait(8)
    assert b.get("bal-uas2") == after
    # The EEPROM's settings are as they were
    assert struct.unpack_from("<I", b.eeprom_bytes(), 1 + 4 * 30)[0] == 0


def test_balance_forced_ends_balanced(board):
    """Level cells: over by itself, also after "bal stop" (a run of its own);
    the lowest cell at the OVP holds it back"""
    b = board(cells=3500, icount="shift=4,sleep=off")
    b.wait(3)
    b.until(lambda: "wire: done" in b.console("wire"), 10)
    assert ext(b, 0xc2, 1, 13) == 1
    b.until(lambda: ext_settings(b)[24:27] == bytes([0, 0, 1]), 20)
    assert "force over: balanced" in b.console("log", quiet=0.5)
    assert "stopped" not in b.console("bal")			# by the settings again
    b.console("bal stop")
    b.until(lambda: "stopped (bal stop)" in b.console("bal"), 5)
    b.set(cell2=3520)
    assert "forced" in b.console("bal force")
    b.until(lambda: b.console("bal").count("Balance  forced: draw"), 20)
    b.console("bal force stop")
    b.until(lambda: "stopped (force over)" in b.console("bal"), 5)
    b.console("eeprom set 3 3450")				# OVP under the cells
    b.console("bal force")
    b.until(lambda: ext_settings(b)[24:26] == bytes([1, 4]), 30)


def test_module_named_empty_answer(board):
    """The real modules answer AT+NAME with an empty line: named, once"""
    b = board(cells=3300, icount="shift=4,sleep=off")
    b.name_answer = b"\r\n"
    b.wait(40)						# past a retry, were one due
    log = b.console("log", quiet=1)
    assert 'module named "' in log and '(it answered "")' in log
    assert log.count("module named") == 1 and "no answer to AT+NAME" not in log
    assert "unknown command" not in b.output()


def test_module_named(board):
    """AT, an OK (no phone connected), then AT+NAME<name>, as the original;
    after a rename from the app, again once no phone is connected"""
    import re
    b = board(cells=3300, icount="shift=4,sleep=off")	# the 30 s retry at once
    b.wait(6)
    names = re.findall(r"AT\+NAME([^\r\n]*)\r\n", b.output())
    assert len(names) == 1 and names[0]
    b.jk(0x9b, data=b"Bench42")			# a phone: no OK to AT now
    b.wait(1)
    b.phone = False				# gone: the next try names it
    b.until(lambda: "AT+NAMEBench42\r\n" in b.output(), timeout=45)
    b.wait(1)
    log = b.console("log", quiet=1)
    assert 'module named "Bench42" (it answered "OK")' in log
    assert "unknown command" not in b.output()
