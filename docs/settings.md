# EEPROM

The original firmware keeps everything in the I2C EEPROM (PB6 / PB7, bit-banged).
The layout below comes from the original settings handler (BD6A24S8P
V19.04 `FUN_08002460`, which also handles the JK protocol's writes).

| Address | Content |
|---|---|
| 0x000 | `0x5a`: settings valid |
| 0x001..0x124 | Settings, u32 words (below). The settings frame ([docs/protocol.md](protocol.md)) is a copy of this block |
| 0x115 | u16 switch bits, inside the settings block (setting 69) |
| 0x119 | u8 smart sleep time, hours |
| 0x125 | marker for the block that follows |
| 0x126..0x249 | Device info block: the device-info frame is a copy of it. Device name at 0x14e, Bluetooth password 0x15e, first-on date 0x16e, user data 0x186, settings password 0x196, user data 2 0x1a6, agency id 0x1d6 |
| 0x24a / 0x24b | `0x5a` marker / float vref, the cell voltage calibration (2.95..3.05, default 3.0) |
| 0x24f / 0x250, 0x252 / 0x253 | The factory's current calibration on 15.41: marker / u16 factor discharge, marker / u16 factor charge, 1000 = 1.0, 750..1250 taken (`FUN_080051fc`, used in `0x08014080`; which is which by the result's sign). This firmware doesn't read them: its own scale is measured ([docs/hardware.md](hardware.md)). The BD6A and the 100 A board have 12 bytes with a sum there instead |
| 0x35c.. | capacity counters (nominal copy, remaining, ...), not decoded |
| 0x370 | u32 count of the event history records the original keeps in flash |
| 0x380 | **This firmware:** current calibration: `0x5a`, u16 charge factor, u16 discharge factor (10000 = 1.0), sum of the 4 bytes (`firmware/calib.h`). Free on this board (all `ff`) |
| 0x3b0 | **This firmware:** SOC, remaining charge: `0x5a`, u32 µAh, sum of the 4 bytes (`firmware/soc.h`) |
| 0x3b6 | **This firmware:** cycle capacity, all the charge discharged: `0x5a`, u32 mAh, sum of the 4 bytes. Cycles = this / nominal capacity |
| 0x3c0 | **This firmware:** charge limit: `0x5a`, upper %, lower %, sum of the two (`prot limit`, `firmware/protect.h`). Free on this board |
| 0x3c4 | **This firmware:** learned full capacity: `0x5a`, u32 mAh, sum of the 4 bytes (`firmware/soc.h`). Absent, 0 or over the nominal: the nominal capacity |
| 0x3ca | **This firmware:** the board's own consumption: `0x5a`, u16 mW, u16 mW in powersave, sum of the 4 bytes (`soc self`). Absent: the board's defaults (`BOARD_SELF_MW`, `BOARD_SELF_MW_SAVE`; 600 / 500 on the 100 A board, 600 / 200 otherwise) |
| 0x3d0 | **This firmware:** charge limit on the highest cell: `0x5a`, u16 upper mV, u16 lower mV, sum of the 4 bytes (`prot limit mv`); upper 0 = off. Takes the place of the SOC one at 0x3c0 when set. Free on this board |
| 0x3e0 | **This firmware:** balance mode: `0x5a`, u8 when (bit 0 charging, 1 idle, 2 discharging; 7 always), u16 idle mA, u16 settle s, sum of the 5 bytes (`bal mode`, `bal idle`, `firmware/balance.h`). Absent or bad: always, 1000 mA, 600 s. Free on this board |
| 0x3e8 | **This firmware:** balancer draw piece: `0x5a`, u16 start, u16 min (0.1 As), u8 double-under %, u16 max (0.1 As, 0 = a full capacitor), sum of the 7 bytes (`bal piece`, `firmware/balance_pick.h`). Absent or bad: 4.0, 1.0 As, 25 %, full. Free on this board |
| 0x400 / 0x480 | **This firmware:** current tables, charge / discharge: `0x5a`, n (2..16), n × (u16 counts × 10, u32 mA), sum of the bytes from n on (`cal table`, `firmware/calib.h`). Free on this board. Without one: the factory table in the MCU flash at 0x0801FC00 (the last page, outside the application: `firmware/jk-bms.ld`, `calib.cpp`) |

## Settings

Setting `n` is a little-endian u32 at `1 + n * 4`. There's no checksum;
the original writes a changed word in place. In the JK protocol, setting
`n` is register `n + 1`.

    eeprom get <n>            one setting
    eeprom set <n> <value>    write it, read back to check

`eeprom set` does no range check: keep to the ranges below. "This board" is
the value read from its EEPROM.

The ranges, defaults and order checks live in the model's table,
`firmware/models/<model>/model.h` (`make MODEL=<model>`, the default
`JK_B1A8S10P`). `firmware/settings.h` works the firmware's constants out
of it at compile time and checks it (`static_assert`), and `make docs` (in
`firmware/`) writes this table from it. Edit the model's file, not the
table.

<!-- settings table -->

From `firmware/models/JK_BD4A8S4P/model.h`.

| n | Setting | Unit | Min | Max | Also must be | This board |
|---|---|---|---|---|---|---|
| 0 | Smart sleep voltage (with the app's Smart Sleep switch, bit 6 of the switch word: the lowest cell at or under it, current under 160 mA, for the smart sleep time, and the board switches off) | mV | 1200 | 4400 | | 4150 |
| 1 | Cell UVP | mV | 1200 | 4400 | < 7, > 10 | 2820 |
| 2 | Cell UVP recovery | mV | 1200 | 4400 | < 4, > 7 | 2850 |
| 3 | Cell OVP | mV | 1200 | 4400 | > 8 | 4200 |
| 4 | Cell OVP recovery | mV | 1200 | 4400 | < 6, > 2 | 4170 |
| 5 | Balance trigger (highest - lowest) | mV | 3 | 1000 | | 10 |
| 6 | SOC 100 % voltage | mV | 1200 | 4400 | < 8, > 4 | 4180 |
| 7 | SOC 0 % voltage | mV | 1200 | 4400 | < 2, > 1 | 2840 |
| 8 | Request charge voltage (RCV) | mV | 1200 | 4400 | < 3, > 6 | 4190 |
| 9 | Request float voltage (RFV) | mV | 1200 | 4400 | | 4100 |
| 10 | Power off voltage (lowest cell at or under it for 60 s, pack current within ±1 A: the board switches off) | mV | 1200 | 4400 | < 1 | 2800 |
| 11 | Max charge current | mA | 1000 | 80000 | | 40000 |
| 12 | Charge OCP delay | s | 2 | 600 | | 60 |
| 13 | Charge OCP recovery | s | 2 | 600 | | 60 |
| 14 | Max discharge current | mA | 1000 | 80000 | | 40000 |
| 15 | Discharge OCP delay | s | 2 | 600 | | 300 |
| 16 | Discharge OCP recovery | s | 2 | 600 | | 60 |
| 17 | SCP recovery (the charge over-current comparator too) | s | 2 | 600 | | 5 |
| 18 | Max balance current (at most ~585 used) | real cell mA here (the original: PA6 mV, [docs/hardware.md](hardware.md)) | 50 | 600 | | 400 (now 1300, PA6 units: ~460 real) |
| 19 | Charge OTP | 0.1 °C | 300 | 800 | > 20 | 700 |
| 20 | Charge OTP recovery | 0.1 °C | 300 | 800 | < 19, > 24 | 600 |
| 21 | Discharge OTP | 0.1 °C | 300 | 800 | > 22 | 700 |
| 22 | Discharge OTP recovery | 0.1 °C | 300 | 800 | < 21 | 600 |
| 23 | Charge UTP | 0.1 °C | -450 | 200 | < 24 | 20 |
| 24 | Charge UTP recovery | 0.1 °C | -450 | 200 | < 20, > 23 | 70 |
| 25 | MOS OTP | 0.1 °C | 500 | 1100 | > 26 | 800 |
| 26 | MOS OTP recovery | 0.1 °C | 500 | 1100 | < 25 | 700 |
| 27 | Cell count (the original: 2..24) | cells | 2 | 8 | | 4 (now 8) |
| 28 | Charge switch | 0/1 | 0 | 1 | | 1 |
| 29 | Discharge switch (turned off and saved after repeated shorts, [docs/hardware.md](hardware.md)) | 0/1 | 0 | 1 | | 1 |
| 30 | Balancer switch | 0/1 | 0 | 1 | | 1 |
| 31 | Nominal capacity | mAh | 2000 | 2000000 | | 30000 |
| 32 | SCP delay (the line must stay low this long, the charge comparator half of it) | µs | 0 | 1000000 | | 1500 (see below) |
| 33 | Start balance voltage | mV | 1200 | 4400 | | 3700 |
| 34..65 | Wire resistance, cell 1..32 | µΩ | 0 | 2000000 | not from the app | 0 |
| 66 | Device address | | 0 | 110 | | 1 |
| 67 | Discharge precharge time (the app's Dischrg. Pre. Chrg. T; 0: none) | s | 0 | 300 | | 0 |

<!-- end of settings table -->

"Also must be" compares with other settings by number: the original refuses
a write that breaks the order (e.g. UVP recovery between SOC 0 % and OVP
recovery). Setting 32 holds 1500, which V19.04 would refuse (0..15): on
this board's 15.41 it's the SCP delay in µs, the app's range 0..1000000
([docs/hardware.md, protection comparators](hardware.md#mosfets-and-protection-comparators)).

The app's settings table names the same fields in the same
order.

## Who uses what

- Balancer (`bal`): 3, 5, 18, 27, 30, 33. Read again every 5 s while it
  runs, so `eeprom set` applies to a running balance.
- Protection (`prot`): 0..4, 10..17, 19..29, 32. Read every 10 s.
- JK protocol: the whole block for the settings frame, 6 / 7 / 31 for the
  SOC estimate. Read every 10 s.
