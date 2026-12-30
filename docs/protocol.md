# JK Bluetooth protocol

What the original firmware speaks over the Bluetooth module (JK02 family),
from BD6A24S8P V19.04 and the official app's own tables.
The module is a transparent bridge, so this is what goes over USART2.

## Commands, app -> BMS

Twenty bytes:

    AA 55 90 EB  <code>  <len>  <data, 13 bytes>  <sum>

`sum` = bytes 0..18 added, low 8 bits. `data` is a u32 little-endian value
for register writes, or text (up to 13 bytes, `len` long) for names and
passwords.

The app fills the unused data bytes with random-looking bytes. The original
ignores them, and so does this firmware.

| Code | Meaning (V19.04 `FUN_08002460`, case = code - 1) |
|---|---|
| 0x01..0x22 | Write setting `code - 1` ([docs/settings.md](settings.md)), range checked |
| 0x23 | Write wire resistance; data byte 4 = cell index |
| 0x24 | Write device address (setting 66) |
| 0x27..0x34 | Single bits of the switch word at EEPROM 0x115 (value 0/1) |
| 0x39 | Smart sleep time, hours (1..100) |
| 0x64 | Voltage calibration: measured pack voltage |
| 0x65 | Reboot after the reply |
| 0x67 | Current calibration: measured current |
| 0x68 / 0x69 / 0x6a | The app's battery type: Li-ion / LiFePO4 / LTO preset (the value is random filler). 15.41 copies a whole settings block over (all but the address: capacity, cell count, wire resistances, switches included); this firmware sets only the 11 cell voltage settings (`PRESETS` in the model's `model.h`). In 19.04, 0x68 is a current calibration instead (4 gains at EEPROM 0x250) |
| 0x6b | A timer (minutes from a setting, or off; 15.41 logs event 0x29 / 0x2a). Not handled |
| 0x6c | Clock sync (`FUN_08006bd4`); the app sends it on connect: seconds since 2020-01-01. This firmware keeps it in RAM (`syslog` shows dates) |
| 0x96 | Cell info: settings frame, device info frame, then cell info every second |
| 0x97 | Device info frame |
| 0x9b | Device name (text) |
| 0x9c | Bluetooth password (text) |
| 0x9d | Factory reset |
| 0x9e | First-on date (text, e.g. `"261128"`); only while it is still `"000000"`. The app sends it on connect |
| 0x9f | User data (text) |
| 0xa0 | Settings password (text) |
| 0xa1 | System log frame (type 05), then the acknowledgement. Bytes 6..: u32 records written in all, u8 slot of the newest (must be (count - 1) % 50, else the app calls the log invalid), 50 x {u32 run time s, u8 event code}; the original's EEPROM 0x256..0x354 as it is (`firmware/syslog.h`: the codes) |
| 0xa2 | User data 2 (text) |
| 0xa3 | Factory reset, calibration included |
| 0xa4 | Agency id |
| 0xff | Into the bootloader for a firmware update ([docs/update.md](update.md)). This firmware does the same with its own bootloader |
| 0xa7 | Detail logs: frames 06 (u16 first index, u8 count ≤ 12, 12 x 24-byte snapshots: RTC time, log code, switches, cell max / min, pack V / A, capacity, temperatures), as many as frame 02's detailLogsCount (≤ 1100). Not on this board's 15.41; this firmware doesn't advertise it, so the app hides the menu |

Accepted without condition: 0x66, 0x96, 0x97, 0x9b, 0x9d, 0xfe, 0xff
(`FUN_08002438`); the rest only in some state (`FUN_08003c56`, state
byte = 3, likely after the password). The original beeps for 10 ms on
each command it accepts.

## Acknowledgement, BMS -> app

After every command the original sends (`FUN_08006b8c`):

    AA 55 90 EB  C8  01  <result>  00 x 12  <sum>      (20 bytes)

`result`: 1 done, 0 refused (out of range), 2 unknown command. **The app
waits for this**: without it the iPhone app times out after about 6 s
("Request device information failure!").

## Frames, BMS -> app

300 bytes:

    55 AA EB 90  <type>  <counter>  <292 bytes>  00  <sum>

`sum` (byte 299) = bytes 0..298 added. Nothing may come before the header:
the iPhone app drops a reply that has other bytes in front of it, even a
log line.

| Type | Content | Original |
|---|---|---|
| 01 | Settings: EEPROM 0x001..0x124 as is | `FUN_0800696c` |
| 02 | Cell info (live data): a RAM block | `FUN_080069c0` |
| 03 | Device info: EEPROM 0x126.. block as is | `FUN_08006a48` |
| 05 | System log | `FUN_08006aac` |
| 06 | Fault records (presumably) | `FUN_08006b24` |

The original sends cell info every second, but only once both 0x97 and
0x96 have been received.

### 01 settings

The EEPROM settings block ([docs/settings.md](settings.md)), word n at 6 + n * 4, then:
270 device address, 274 discharge precharge time (s), 278 current range,
282 switch word, 284 / 285 heating start / stop, 286 smart sleep hours,
287..295 **enable flags** (EEPROM 0x11a): bit n shows the app's settings
field n - 1. The app edits a field only when its write command's bit is
also set in the device info's command support flags (150..181, bit n =
command n). This firmware sends both from the model's file (each setting's
`field` / `code` and `APP_SHOW_EXTRA` / `APP_COMMANDS_EXTRA` in
`firmware/models/<model>/model.h`), in place
of the EEPROM copy's: the original's plus the discharge precharge time
(field 36, command 0x25).

### 03 device info

Byte offsets in the frame, from the app's table (`JK-BXAXS-XP`):

| Offset | Size | Field |
|---|---|---|
| 6 | 15 | Model ("vendor id"), `JK_BD4A8S4P`: the app picks its protocol table by this name |
| 21 | 1 | Max cells (0 here) |
| 22 | 8 | Hardware version, `15S` |
| 30 | 8 | Software version, `15.41` |
| 38 | 4 | Total run time, s |
| 42 | 4 | Power-on count |
| 46 | 16 | Bluetooth name |
| 62 | 16 | Bluetooth password (the app's login) |
| 78 | 8 | First-on date |
| 86 | 16 | Serial number |
| 102 | 16 | User data |
| 118 | 16 | Settings password |
| 134 | 16 | User data 2 |
| 150 | 32 | Command support flags |
| 182 | 2 | Agency id |
| 184.. | | UART / CAN protocol numbers and enables, hardware options, buzzer and dry contact triggers, data storage period, RCV / RFV time, ... |
| 287 | 11 | Enable flags |
| 298 | 1 | Protocol version (0 = default) |

### 02 cell info

| Offset | Size | Field |
|---|---|---|
| 6 | 2 x 32 | Cell voltages, mV |
| 70 | 4 | Cell status bits |
| 74 / 76 | 2 / 2 | Average cell, highest - lowest, mV |
| 78 / 79 | 1 / 1 | Highest / lowest cell, index from 0 |
| 80 | 2 x 32 | Balance wire resistance, mΩ |
| 144 | 2 | MOS temperature, 0.1 °C |
| 146 | 4 | Wire resistance status bits |
| 150 | 4 | Pack voltage, mV |
| 154 | 4 | Pack power, mW |
| 158 | 4 | Current, mA, charge positive |
| 162 / 164 | 2 / 2 | Battery temperatures 1 / 2, 0.1 °C |
| 166 | 4 | System alarm bits, as the original sets them: 0 abnormal balance wire, 1 MOS OTP, 2 cell count not equal to the settings, 4 cell OVP (the app: "battery is fully charged"), 6 charge OCP, 7 charge short current (comparator), 8 / 9 charge OTP / UTP, 10 CPUAUX anomaly (no aux frame), 11 cell UVP, 13 discharge OCP, 14 discharge short circuit, 15 discharge OTP, 16 / 17 charging / discharging MOS not normal (over 1 A for 30 s with them off; kept until reset), 22 temp sensor abnormal (the MOS sensor or a battery one missing; not the battery ones while bypassed), 24 SCP release failed |
| 170 | 2 | Balance current, mA, signed: negative while drawing from a cell (the original sends its PA6 millivolts, this firmware the real current) |
| 172 | 1 | Balance state: 0 off, 1 charging a cell, 2 discharging one |
| 173 | 1 | SOC, %, rounded to the nearest (this firmware) |
| 174 / 178 | 4 / 4 | Remaining / full capacity, mAh |
| 182 / 186 | 4 / 4 | Cycle count / cycle capacity, mAh |
| 190 | 1 | SOH, % |
| 191 | 1 | Precharge |
| 192 | 2 | User alarm |
| 194 | 4 | Run time, s: the app shows each log record as "Before [this - its time]" and lists none if any is later. This firmware: total run time, kept (EEPROM 0x146, as frame 03's) |
| 198 / 199 | 1 / 1 | Charge / discharge MOSFET |
| 200 | 2 | User alarm 2 bits |
| 202..213 | 2 x 6 | Protection release times, s |
| 214 | 1 | Sensors present: bit 0 MOS, 1..5 battery T1..T5 |
| 216 | 1 | Heating |
| 220.. | | Calibration factors, PWM duties, heater current, relay, ACC, charger plugged, ticks, T3..T5 at 254 / 256 / 258, RTC, log count, ... |
| 270 | 4 | Time to smart sleep, s: counts down from the smart sleep time while it applies (original `FUN_0800954e`) |
| 275 | 1 | Cell type: 0 LFP, 1 Li-ion, 2 LTO; the original derives it from cell OVP (setting 3): < 2800 LTO, < 4000 LFP, < 4500 Li-ion, else 3 (`FUN_08009c7a`) |
| 287 | 12 | **Enable flags**: bit n shows field n of the table |

The app shows a field only when its enable bit is set. Bit n belongs to field
n in the app's table, numbered from 1: bit 1 is cell voltages, 3 average,
8 MOS temperature, 10 pack voltage, 12 current, 13 / 14 temperatures, and so on.
`firmware/jk_protocol.cpp` sets the bits for the fields it fills. With all zeros
the status page stays empty.

## Settings import (.jkcfg), app -> BMS

The app's Import/Export saves a `.jkcfg`: 600 bytes, the settings frame
(01) and the device info frame (03), as the BMS sent them. On import
(app 6.4.10, `v3/r`) it sends them back as 300-byte frames with the type
changed and the checksum adjusted: the device info as **07**, then 0.8 s
later the settings as **04**, and shows the acknowledgement of each.

The original (V21.02 `0x08003fac`):

- **07**: taken only when the model (bytes 6..21) and the software version
  (30..37) equal its own exactly, plus a few range checks (`0x08006372`).
  It keeps only the Bluetooth password, the settings password and the two
  user data fields from the file (`0x08003f0c`), never the name or serial,
  and notes the time
- **04**: taken only shortly after an accepted 07: under 10 counts of a
  clock (RAM 0x20000138, against the 07's time at 0x20004354), so in QEMU 0.8 s after it worked (the app's
  wait) and 1.5 s didn't, with settings that pass its own checks (`0x0800609c`);
  the whole block 1..0x124 is written, wire resistances included

So a file from a board on another firmware version is refused as a whole
(`C8 01 00`). `tools/jkcfg-retarget.py OLD.jkcfg --sw 21.02` rewrites the
version and the checksum; checked in QEMU on V21.02.

This firmware (`jk_import()`, `firmware/jk_write.h`) takes them as the original,
except that the 07 needs the model only, not the version, so a stock
export comes in as it is:

- **07**: the model must be this board's (its device info block's, else
  the built-in); the same four fields are kept, the name and serial stay
- **04**: only within 3 s of an accepted 07, once. Every app setting is
  checked for range and order against the file's own values (as an app
  write), wire resistances under 2 Ω; any failure writes nothing. Then
  the whole block 1..0x124 is written (changed bytes only) and reloaded
- The frame is received into the send buffer (no RAM to spare on 20 KB):
  no cell info goes out while one comes in; a half frame is dropped after
  5 s of a quiet link. Console text starting with `U` (the header's 0x55)
  is held and given back, not lost

## This implementation

`firmware/ble.cpp`, `firmware/jk_protocol.cpp`:

- 0x97: device info, then the acknowledgement. Bytes 6..149 (names,
  passwords, date, counters; run time + uptime) from the EEPROM block at
  0x126. Bytes 150..297 are the original's values: it fills
  them at run time (command support flags, protocol bitmaps, enable
  flags), and with the EEPROM's zeros the app hides the settings password
  button and the cell type choice.
- 0x96: settings (the EEPROM block), device info 5 ms later, the
  acknowledgement, then cell info every second from the protection task's
  readings, the aux chip and the balancer. The app shows the charge and
  discharge switches (settings 28 / 29) from the settings frame only: when
  one changes without the app (the charge limit, the console), the settings
  frame goes again, before the next cell info.
- Writes (`firmware/jk_write.cpp`): settings 0x01..0x22 with the
  original's range and order checks (cell count at most 8), wire
  resistance, device address, switch bits, smart sleep hours, and the
  text fields of the device info block, all into the EEPROM. Voltage (0x64,
  measured pack mV) and current (0x67, measured mA while it flows)
  calibration, saved (`firmware/calib.h`). Clock sync (0x6c) is kept
  in RAM for the system log's dates, and sent back in frame 02's RTC
  counter (262, u32, s since 2020-01-01; 0 until synced), which the app
  shows as the BMS time. Unknown commands get result 2. Protection
  reads the settings again at once, the balancer within 5 s.
- Wire resistance (fields 7 and 9 of frame 02) from the scan, see below.
- SOC: charge counting (`firmware/soc.h`), started from a straight line
  between the SOC 0 % and 100 % voltages (settings 7 and 6) on the average
  cell; 100 % only once full, 99 % at most until then.

The console shares the link: a JK command switches the live log off first,
so no text lands in the app's stream ([docs/console.md](console.md)).

## RS485: JK BMS RS485 Modbus V1.0

The app's protocol "001" on USART1 (PA9 / PA10), as stock V21.02 has it
there (its protocol table entry 1: detector 0x080108e6, handler
0x08010886), for JK-BMS-MONITOR, an ESP32 or any Modbus master.
`firmware/modbus.cpp` (the protocol), `firmware/rs485.cpp` (the line: the
Bluetooth task serves it, in its send buffer).

- Modbus RTU, 115200 8N1, CRC-16/Modbus. Requests to the device address
  (setting 66, register 0x1108) only, replies from it. A bad CRC gets
  exception 4, as stock; unlike stock, address 1 isn't also taken.
- 0x03 read: the register number is a byte offset into an image, the
  Bluetooth frame's 292 bytes after its 6-byte head: 0x1000 settings
  (frame 01), 0x1200 live data (frame 02), 0x1400 device info (frame 03).
  Even, 1..123 registers, inside the 292 bytes. Multi-byte fields are
  big-endian, as stock's image builders swap them (0x080101a2, 0x0800ff4e,
  0x0801031e); text and single bytes as they are. Stock swaps live data
  0xda twice where 0xe0 is meant: 0xe0 is swapped here.
- 0x10 write: one of stock's registers (table at 0x08016f6c), each a
  Bluetooth command and its length; the count must be the length / 2:

  | Registers | Bytes | Command |
  |---|---|---|
  | 0x1000 + 4 (n - 1) | 4 | setting n, 0x01..0x22 |
  | 0x1088 + 4 k | 4 | 0x23, cell k's wire resistance |
  | 0x1108 / 0x110c / 0x1110 | 4 | 0x24 address, 0x25, 0x26 |
  | 0x1114, 0x1116, 0x1118, 0x1122 | 2 | 0xbe, 0xbf, 0x39, 0xc6 |
  | 0x1428 / 0x1438 / 0x1460 / 0x1470 / 0x1480 | 12 | 0x9b name, 0x9c password, 0x9f, 0xa0, 0xa2 |
  | 0x1448 | 8 | 0x9e first-on date |
  | 0x14b0 .. 0x1510 | 2 / 4 | 0xa4, 0xc0, 0xa8, 0xc1, 0xab, 0xac..0xb2, 0xc2, 0xb5, 0xb6, 0xc7 |
  | 0x1600 / 0x1606 | 4 | 0x64 voltage, 0x67 current calibration |
  | 0x1604 .. 0x162a | 2 | 0x65, 0x68..0x6b, 0x6c (4), 0x66, 0x9d, 0xa3, 0x97, 0x96, 0xc3, 0xa7, 0xa1, 0xff, 0xc4, 0xfe |

  The data as stock gives it to the command (0x080105b8): over 4 bytes as
  they come (text), 3..4 bytes a big-endian u32, 2 bytes as they come but
  for 0xbe, 0xa4, 0xc4, 0xfe, 0xb5 (a big-endian u16). Then the same
  checks and EEPROM writes as from the app (`jk_write.cpp`). The reply
  echoes register and count.
- 0x161c / 0x161e / 0x1620 (0x97, 0x96, 0xc3): the 300-byte frame 03 / 01
  / 02 on the line, then the reply, as the monitor polls. 0x1624 (0xa1):
  the system log frame. 0x1626 (0xff): the reply, then into the bootloader,
  which takes the monitor's XMODEM on the same line ([docs/update.md](update.md)).
  0x162c, the settings import (311 bytes), isn't taken: its bytes are
  skipped.
- Exceptions: function | 0x80, then 1 (function), 2 (register: not in the
  table, odd, too many, past the image), 3 (value: wrong length, or the
  command refused), 4 (CRC).

The board drives no direction pin (stock sets up only PA9 and PA10): the
transceiver turns the line itself.

## Extensions

Commands the stock firmware doesn't have, so the stock app sees the stock
protocol, and an app that knows them can tell the two firmwares apart and
use more. Same 20-byte commands, same 300-byte frames and sums
(`firmware/jk_protocol.h`).

**Detect:** from the device info frame (03, the answer to `0x97`, which
every client asks for): this firmware puts a marker in the first spare field of the
app's table (`备用1`, no member name, so the app doesn't read it; zeros
from the original):

| Offset | Size | Field |
|---|---|---|
| 206 | 8 | `JKCUSTOM` |
| 214 | 1 | Extension protocol version: 1 |
| 215 | 2 | Capabilities, u16 (as frame 0x10's, low half) |
| 217 | 1 | 0 |

Send the commands below only once the marker was seen: the stock firmware
beeps at every command, unknown ones too. (Sent to stock anyway, 15.41
doesn't answer them at all, V19.04 acknowledges with result 2.)

| Code | This firmware | Stock |
|---|---|---|
| 0xC0 | Frame 0x10, extension info; ack 1 | no answer (15.41) / ack 2 |
| 0xC1 | Frame 0x11, extension settings; ack 1 | as above |
| 0xC2 | Write a setting: value u32 at byte 6, setting id at byte 10 (a second value, u16 at byte 11, for id 7); ack 1 done, 0 refused (out of range, or the EEPROM write failed), 2 unknown id | as above |
| 0xC3 | Frame 0x12, current calibration; ack 1. May be polled: it isn't logged | as above |

**Frame 0x10, extension info:**

| Offset | Size | Field |
|---|---|---|
| 6 | 8 | Magic `JKCUSTOM` |
| 14 | 1 | Extension protocol version: 1 |
| 16 | 4 | Capabilities, u32: bit 0 charge limit, bit 1 balance cells in frame 02, bit 2 balance mode (frame 0x11 from 18, ids 3..5), bit 3 current calibration (0xC3, frame 0x12, ids 6..12), bit 4 forced balancing (frame 0x11 from 24, id 13) |
| 20 | 24 | Firmware build (date and time), text, NUL padded |
| 44 | 1 | Board cells (most) |

**Frame 02, balance cells:** in the app's spare field 73 (`备用10`,
282..286, no member name: the app doesn't read it, and its enable bit stays
off). The balancer works one cell at a time: 172 tells whether it is
drawing (2) or pushing (1) right now, these which cells.

| Offset | Size | Field |
|---|---|---|
| 282 | 1 | Cell drawn from (the highest), from 1; 0 none |
| 283 | 1 | Cell pushed into (the lowest), from 1; 0 none |
| 284 | 3 | Reserved, 0 |

Both are 0 while 172 is 0. From 1 so the stock firmware's zeros read as
"none"; still, read them only with capability bit 1.

**Frame 0x11, extension settings** (fields are only ever added after the
last; the version and capabilities tell which there are):

| Offset | Size | Field |
|---|---|---|
| 6 | 1 | Charge limit kind: 0 off, 1 SOC, 2 highest cell |
| 7 | 1 | SOC upper, % |
| 8 | 1 | SOC lower, % |
| 9 | 2 | Highest cell upper, mV |
| 11 | 2 | Highest cell lower, mV |
| 13 | 2 | mV range allowed, from (2000) |
| 15 | 2 | mV range allowed, to (4500) |
| 17 | 1 | State: bit 0 upper reached, bit 1 lower reached, bit 2 armed (charging was switched on under the upper: it switches off there) |
| 18 | 1 | Balance when: bit 0 charging, bit 1 idle, bit 2 discharging; 7 always (no current check, the default) |
| 19 | 2 | Idle current, mA: the pack is idle within ± this (default 1000) |
| 21 | 2 | Settle time, s: idle only after this long within it (default 600) |
| 23 | 1 | Pack state, as the balancer sees it: 0 no current reading, 1 charging, 2 idle, 3 discharging, 4 settling |
| 24 | 1 | Balancing forced: 1 now, 0 by the settings |
| 25 | 1 | ... what holds it back meanwhile: 0 nothing, 1 the first readings, 2 a cell reading is invalid, 3 wire resistance abnormal, 4 even the lowest cell at the OVP, 5 even the highest at the UVP, 6 a pause after a fault |
| 26 | 1 | How the last forced run ended: 0 none since the start, 1 balanced, 2 stopped, 3 ten faults in a row |

**0xC2 setting ids:**

| Id | Value | Range |
|---|---|---|
| 0 | Charge limit off (value ignored) | |
| 1 | SOC charge limit: upper % \| lower % << 8 | 1 <= upper <= 100, lower < upper |
| 2 | Highest cell charge limit: upper mV \| lower mV << 16 | 2000 <= lower < upper <= 4500 |
| 3 | Balance when: bits as frame 0x11's 18 | 1..7 |
| 4 | Idle current, mA | 100..50000 |
| 5 | Settle time, s | 0..36000 |
| 6 | Current table: begin an edit. Direction (0 charge, 1 discharge) \| 0x100 to start empty, else from the points in use | |
| 7 | ... set a point: value mA, second value counts x 10. Replaces the point at the same counts, else adds one | mA 0..200000, counts x 10 1..65535, 16 points |
| 8 | ... delete the point at these counts x 10 | |
| 9 | ... save. Direction, the one being edited | 2..16 points, mA not falling as the counts rise |
| 10 | Remove a direction's table (its user table: a factory one, else the factor, is used again) | 0..1 |
| 11 | Share: 0 each direction its own table, 1 the charge table for both, 2 the discharge table for both | that direction has a table |
| 12 | Extrapolate: write this direction's table from the other's, scaled. Direction to write | the other has a table of its own |
| 13 | Forced balancing: 1 start, 0 stop. Not saved | 0..1 |

One kind of charge limit at a time: setting one turns the other off. Saved
in the EEPROM, acts at once, as the console's `prot limit`
([docs/console.md](console.md) has the rules).

Balance mode (ids 3..5): the balancer runs only in the pack states its
bits allow. Charging is over + the idle current, discharging under -,
idle once within it for the settle time (settling until then: the cells
relax first, and nothing balances). Any mode but 7 blocks balancing
without a current reading. Saved in the EEPROM (0x3e0), acts from the
next 1 s slice, as the console's `bal mode` / `bal idle`.

**Forced balancing** (id 13, console `bal force`): balances now, whatever
the balancer switch, start voltage, trigger and balance mode say, until
the cells are within the readings' noise (4 mV on the 40 A board), a
stop, or 10 faults in a row. Then the settings decide again: a balancer
they allow keeps running after a stop. Nothing is saved, a restart
forgets it. The checks at 25 still hold it back (it goes on once they
clear), and the maximum balance current stays setting 18.

### Current calibration

Per direction a table of up to 16 points, counts of the current sensor to
real mA, linear between them; past the ends the slope of a line through
all of them. Without a table a single factor scales the board's nominal
current (the app's own calibration, `0x67`). The pack current everywhere
(display, SOC, protection) comes from this.

**Frame 0x12** (answer to 0xC3):

| Offset | Size | Field |
|---|---|---|
| 6 | 1 | Share, as id 11 |
| 7 | 1 | Most points a table: 16 |
| 8 | 1 | Charge points from: 0 no table (the factor), 1 factory (flash), 2 user (EEPROM), 3 the other direction (shared) |
| 9 | 1 | Discharge points from, the same |
| 10 | 1 | Charge points |
| 11 | 1 | Discharge points |
| 12 | 1 | Flags: bit 0 the current below is valid, bit 1 there is a user charge table, bit 2 a user discharge table, bit 3 a factory charge table, bit 4 a factory discharge table (each in use or not), bit 5 JK's own factory correction is there and used (100 A board; it's under every table and factor), bit 6 always 1: bits 3..5 are told (0 from builds before them: unknown), bit 7 the scale built into the firmware was measured on this model (the 40 A board: 77.5 mA a count + 131, both ways; measured charging only) and is used where a direction has no table |
| 13 | 1 | Sensor frame number, low byte: a new one about every second |
| 14 | 2 | Charge counts now |
| 16 | 2 | Discharge counts now |
| 18 | 4 | Current now, mA, signed, + charging |
| 22 | 4 | The same before the temperature correction |
| 26 | 4 | Discharge mA per charge mA at the same counts, 10000 = 1.0. Always there, with or without tables. 10000 on the 40 A board (1:1), about 20000 on the 100 A one (2:1; its factory factors shift it a little, 20009 measured on one) |
| 32 | 16 x 6 | Charge points in use: u16 counts x 10, u32 mA |
| 128 | 16 x 6 | Discharge points in use |

**Editing** works on one staged copy: 6, then any 7 and 8, then 9.
Nothing changes in use before the save, and a refused save keeps the copy
for correcting. There is one copy for all, the console's `cal table`
included: a new 6 drops the last one, and the staged points aren't in
frame 0x12, so an app keeps its own list. The reason for a refusal is in
the log. To change one point: 6 (direction), 7 or 8, 9.

**Both directions:** id 11 is a switch, the other direction then always
follows the shared table, its own is kept but not used. Id 12 is a one-time
copy, a table to edit further. Both multiply (charge to discharge) or
divide the mA by the ratio at offset 26, so an app can show it beforehand
("x 2.00"). That is the board's nominal ratio, not a measurement: check
the result at one known current (a 100 A board measured 2.07 at 36 A).

Id 12 overwrites the user table of the direction it writes, corrections made
by hand included, and there is no undo: an app should ask first when that
direction has one (flags at offset 12, bits 1 and 2), and can keep its points from frame
0x12 to write them back, if they are the ones in use (offset 8 / 9 = 2). Id 11 loses
nothing. While neither direction has a table both use the board's scale; a
table for one doesn't change the other unless shared or copied.

**Calibrating by steps**, as an app would:

1. Read 0xC3. Keep the ratio and the points.
2. For each step the user sets the current and enters what the meter
   shows. Poll 0xC3 about once a second and average the direction's
   counts over some 10 different frame numbers (13); start over when they
   spread over more than 2 counts, the current isn't steady. The average
   x 10 is the point's counts, that's what the tenths are for.
3. The point's mA: the meter's, times (value at 22) / (value at 18), as
   the table is applied before the temperature correction. Take the
   counts from the direction of the sign at 18.
4. At least 2 points, sorted, rising in both. 6 with 0x100, 7 for each,
   9, each after the last one's acknowledgement.
5. Read 0xC3 again and compare; then 11 or 12 for the other direction if
   it can't be measured.

Protection works from this current too: a table that reads low trips the
over-current protection late (the short circuit protection is hardware
and isn't affected).

A factory table (this firmware's, in flash) is only told about, by its flag, unless it
is the one in use; it is written from the console only (`cal table`).

Kept in the EEPROM: tables at 0x400 (charge) and 0x480 (discharge), the
share at 0x470.

## Wire resistance

The original (BD4A8S4P 15.41 and BD6A24S8P 19.04 alike) measures it before
its sampling loop starts: at power-up, and again whenever that loop ends
because a cell reads outside 600..4800 mV or the cell count setting
changed (the loop re-reads the cells until all are there, then scans).
Not periodically. 15.41: `FUN_0800c4ac` loops `FUN_0800b782` (cells),
`FUN_0800bc70` (scan), `FUN_0800c1cc` (sampling with balancing).

1. Empty the capacitor: push until it reads "empty" (15.41 into cell 1,
   `FUN_0800b9ea`; 19.04 into the lowest cell).
2. Per cell: select it with the converter and the measurement on, ramp the
   draw (from 20 %, +5 % every 20 ms) until the PA6 change reaches the max
   balance current, setting 18 (`FUN_0800bb9e`).
3. Read the cell 5 times under that current (`FUN_0800baee`): drop = the
   last calibrated reading minus the loaded one, which skips the
   calibration: `(raw * 1.68 / 4096 - 0.0005) * 1000` mV. Then
   R = Σ(drop * 1000 / PA6 mV) / 5 / 4, into frame 02 at 80 (the app
   shows it / 1000 as Ω).
4. Outside 5..4000: the cell's bit in the status at 146.

Each time it decides whether to balance (`FUN_0800bd22`) it judges the
stored values again: abnormal when R > min((average cell - 1200) * 1000 /
limit, 4000) / 4 or R < 5, limit = setting 18. With R from step 3 that is,
in millivolts and free of its units:

    abnormal: drop > min(average cell - 1200, 4 * limit)  or  drop < limit / 50

(the cell would sag under 1.2 V through its wire, or the drop makes no
sense). Any abnormal cell sets system alarm bit 0 (frame 02 at 166) and
blocks balancing; a cell outside 600..4800 sets bit 2, also blocking.

The scan is only shown. The compensation uses the settings instead (34 +
cell, µΩ, written by command 0x23): cell mV -= pack mA * µΩ / 1 000 000
(`sample_cells`).

V21.02 (100 A board, `0x0800cac2`, judged at `0x0800cce4`) does the same,
but turns PA6 into mA first: PA6 mV * 1000 / 510, R = Σ(drop * 1000 / mA)
/ 5 / 4, and limit is in those mA too.

This firmware (`firmware/balance.cpp`): the same scan and the same number, with
each board's own scale (`BOARD_BAL_JK_DIV`), so it compares with a stock
BMS; only the drop is from calibrated readings both ways. It isn't real
milliohms: that would be drop / the real cell current, 4 times this on the
100 A board and about 11 times on the 40 A one. The drop is the whole
path's, the board's switches and diodes included (40 A board: ~765 mV at
~450 mA, alike on every cell), so cells differ only by their wires.
`wire` on the console shows the drop and the real current.
The abnormal rule is the original's, on the measured drop,
re-judged with the cells' average every 5 s while the balancer runs (each
pick), and a cell the scan couldn't measure counts as abnormal. Rescans:
power-up, `wire scan`, the cell readings or the cell count setting coming
right again, and every 30 min while an abnormal wire blocks balancing (the
original waits for a reset).
