# Bluetooth console

The firmware has a text console on the same Bluetooth link as the JK
protocol:

    tools/ble-console/ble-console.py -a <address>     # or -n <name>

Use `-a` with the address: when the BMS isn't advertising, a name scan can
connect to some other device. If the BMS stops advertising, a stale BlueZ
connection is holding it: `bluetoothctl disconnect <address>`.

On connect the console prints the log so far, then follows it live. Typing
a command attaches the console. A JK client (app, jkmonitor) sending a
command detaches it again, and from then on no log text goes into the
client's stream. Only one connection at a time: close the app to use the
console, and the other way round.

Commands run one at a time, holding the hardware lock (shift register,
cell taps, EEPROM bus). `help` lists them.

| Command | |
|---|---|
| `status` | Overview: cells, SOC, current, MOSFETs, temperatures, protection, balancer. With 0.1 A or more in or out (averaged over ~1 min, own use counted in): the time until empty, or when charging until the SOC charge limit's upper value (past it, or no SOC limit: until full, noting a passed limit). The last part to full runs slower (the charger tapers): it reads short there |
| `watch [s] <command>` | Runs the command again every s seconds (0.5..3600, default 2), redrawn in place (line by line over the last run, no flashing), e.g. `watch status`, `watch 5 aux`. Any input (Enter) stops it, and so does a JK app connecting |
| `log` / `quiet` | Live log on / off |
| `uptime`, `heap`, `tasks`, `reboot`, `poweroff` | |
| `update` | Into the bootloader, for `tools/ble-update.py` ([docs/update.md](update.md)) |
| `beep [hz] [ms]` | |
| `cells [delay_ms]` | Measure the cells |
| `cal [mV\|current mA\|reset]` | Calibration, saved to the EEPROM: cell voltages to a measured pack voltage (as app command 0x64), current to a measured current while it flows, at least 0.8 A (0x67) |
| `cal factor charge\|discharge <f>` | Set a direction's current factor (10000 = 1.0), saved |
| `cal table [charge\|discharge clear \| edit \| add <counts x 10> <mA> \| del <counts x 10> \| save \| off \| copy \| factory \| factory off]` | Counts → mA table per direction, up to 16 points, linear between them, past the ends the slope of a line through all points (`tools/jk-cal-current.py` writes it). `save`: user table (EEPROM); `factory`: factory table in the MCU flash (last page, kept by updates). Used: user, else factory, else the factor. `clear` starts empty, `edit` from the points in use; `add` at counts already there replaces the point; `copy` writes this direction's user table from the other's, scaled by the board's ratio |
| `cal share off\|charge\|discharge` | That direction's table for both, scaled by the board's ratio; saved |
| `aux` | Aux chip receiver: counters, last frame, current, temperatures |
| `aux watch on\|off` | A log line at each change of the current counts, to find where each count starts with a meter |
| `mos [off \| chg\|dsg\|pre\|heat on\|off]` | MOSFETs; `on` is refused while protection blocks it. `dsg on` goes through the precharge (setting 67), as auto mode does; `status` shows its progress. In auto mode protection switches charge / discharge back on after `off` (a note says so): `prot auto off` first, or turn the switch off (`eeprom set 28\|29 0`) |
| `mos pulse <us> [count] [gap_us]` | Scope test for pulsed precharge: discharge MOSFETs on for `us` (1..50) with interrupts off, `count` times (1..60000, default 1), `gap_us` apart (20..100000, default 1000), 30 s in all at most (protection waits meanwhile). A pulse ends at once when the short circuit comparator trips (not counted as a short); the burst stops if it stays low. Needs `prot auto off` and `mos dsg off` |
| `prot [auto on\|off]` | Protection: faults, what they block. Auto mode (on after reset, as the original) switches charge and discharge on by itself when allowed; `off` for manual tests |
| `charge on\|off` / `discharge on\|off` | The charge / discharge switch, as the app sets it (setting 28 / 29, saved): protection follows it. No argument: shows it |
| `prot limit <upper> <lower>` / `prot limit mv <upper> <lower>` / `prot limit off` | Charge limit, on the SOC (%) or on the highest cell (mV, 2000..4500): reaching the lower sets the charge switch (the app's) on, reaching the upper sets it off when it was switched on under the upper (by the lower, or by hand between or under the lower). Switched on by hand over the upper: charges to full. Switched off by hand: stays off, under the lower too. A cell relaxing after charge off isn't a switch on. At start a limit reached already doesn't act; a limit just set acts at once. One kind at a time, saved in the EEPROM. The mV one waits 5 s over the upper (not one spike) and 30 s under the lower (not a load's sag) |
| `syslog` | The app's system log (frame 05), newest first: run time, date (once the app has sent its clock) or how long ago, event. Records: power on, power-offs and why, protection trips and releases (stock's codes, per cell for OVP / UVP), switches, MOSFETs not normal, SCP lockout, presets |
| `soc` / `soc self <mW> <mW>` / `soc capacity reset` | SOC, learned full capacity, learning progress, the board's own consumption. `self`: own use with Bluetooth on / off (powersave), counted out of the SOC; defaults per board (`BOARD_SELF_MW`, `BOARD_SELF_MW_SAVE` in its `board.h`): 600 / 500 mW on the 100 A board (measured), 600 / 200 otherwise; `capacity reset`: full capacity back to nominal |
| `soc total <Ah>` / `soc remaining <Ah>` / `soc remaining <N>%` | Counters copied from another BMS (a board swap). `total`: all the charge discharged, up to 3 decimals (`soc total 1927.3`); the app's cycles follow as total / nominal capacity. `remaining`: the SOC, in Ah or percent of the full capacity, at most full. Both are taken at the next reading (0.5 s) and saved to the EEPROM then. Without the cells full, 100 % doesn't stay: the counting goes on from 99 %, as always |
| `bal [status]` | Balancer state: the cells drawn from and pushed into, the group drawn from in turn (cells within the reading noise of the highest), currents, totals, the piece, the mode |
| `bal start [s] [cells]` | Balance in the background, `s` seconds (0: until stopped). It already runs from power-up; it idles while the settings don't allow balancing. Setting 18 is used up to 1000 (app: 600). A fault (over 1300, cell out of range) ends only that burst: a pause, then a fresh ramp; 10 in a row stop the run |
| `bal stop` | |
| `bal force [stop]` | Balance now, whatever the switch, start voltage, trigger and mode say ([docs/protocol.md, "Extensions"](protocol.md#extensions)), until balanced or `bal force stop`; not saved |
| `bal mode [all \| letters c i d]` / `bal idle <mA> [settle s]` | When balancing may run, by the pack current (saved, EEPROM 0x3e0): `c` charging (over + idle mA), `i` idle (within ± idle mA for the settle time; settling until then, no balancing), `d` discharging; e.g. `bal mode id`: not while charging. `all` (default): no current check, as the original; anything else blocks without a current reading. Idle 100..50000 mA (1000), settle 0..36000 s (600). No argument: shows them and the pack state, also in `bal status` |
| `bal freq [draw <kHz> \| push <kHz>]` | The balancer's PWM frequencies, until the next boot (RAM only): draw 50..600 kHz, push 10..600 kHz. Defaults per board (`BOARD_BAL_DRAW_KHZ`, `BOARD_BAL_PUSH_KHZ`): the original's 300 / 120 (15.41 and V21.02, read in QEMU), the 100 A board 300 / 300 (measured, the drawn charge back: 56–57 % against 52 % at 120 kHz and 42 % at 30). The next slice ramps from the bottom (the same duty is another current). An experiment on the losses: the 100 A board's 1 µH coil, its 220 µF filter capacitors and the transistor run hot. No argument: shows them, also in `bal status` |
| `bal piece [start\|min <As> \| max <As>\|full \| grow <%>]` | The draw piece (saved, EEPROM 0x3e8): a draw ends at a full capacitor or once it drew the piece, then the push to empty. After each cycle: overshoot (the source under the target or under every other cell, the target over every other cell, by 2 mV) halves it; a draw stopped at full caps it at what it drew; the gap between the two cells closed by under `grow` % doubles it. Within min..max. A cycle whose two cells started under the board's reading noise apart (`BOARD_CELL_NOISE_MV`: 3 mV on both boards; balancing stops no lower than 1 mV over it, nor over the trigger) isn't judged: the piece stays. Start (after boot or a change) 4.0 As, min 1.0, grow 25 %, max full; As with one decimal. No argument: the size now, its last change and the settings, also in `bal status`. Changes are logged (`bal: piece 4.0 As -> 8.0 As (doubled: ...)`) |
| `bal draw\|push <cell> [ms] [limit] [hold]` | One traced burst, not while balancing |
| `wire [scan]` | Wire resistance: last scan (mΩ by JK's formula, drop under the scan current, ABNORMAL) and each cell's setting; `scan` runs it again (balancing pauses meanwhile) |
| `eeprom` | Dump the EEPROM |
| `eeprom write <addr> <hex>` | Raw bytes: hex address 0..7ff, up to 16 bytes, read back; answers `EW <addr> ok` or `EW <addr> fail <why>`. For `tools/eeprom-restore.py` |
| `eeprom get <n>` / `eeprom set <n> <value>` | A setting ([docs/settings.md](settings.md)), no range check; protection reads the settings again at once after a set |
| `sr ...`, `adc` | Low level, for finding hardware |
| `scan ...`, `pin ...`, `i2cscan` | The same, only in a `make HWSCAN=1` build |

## Protection

`firmware/protect.h`: a task checks cells, current and temperatures every
500 ms against the EEPROM settings and keeps the charge or discharge
MOSFETs off while a fault blocks them.

- Charge is blocked by: cell OVP, charge over-current, the PB3 comparator,
  charge over- and under-temperature, MOS over-temperature, and the charge
  switch being off.
- Discharge is blocked by: cell UVP, discharge over-current, the PB0 short
  circuit comparator, discharge over-temperature, MOS over-temperature,
  and the discharge switch being off.
- Both are blocked by: no aux frame for 3 s, or a cell reading outside
  600..4800 mV.

The comparators switch their MOSFET off in an interrupt. The short
circuit trip is tested on a real board; the charge over-current
comparator's isn't yet.
