# Hardware

JK BMS board JK_BD4A8S4P (8 cells, 40 A, 0.4 A active balancer), with the original
MCU replaced by an STM32F103C8T6 (128K flash, 20K RAM). 16 MHz crystal, PLL
to 72 MHz. What differs on the 100 A board: [docs/jk-b1a8s10p.md](jk-b1a8s10p.md). Function
names like `FUN_0800c56e` are addresses in the original BD6A24S8P V19.04
firmware (loaded at 0x08002000).

## Pins

| Pin | Use |
|---|---|
| PA1 | Power button, read through the ADC (the level follows the supply) |
| PA2 / PA3 | USART2 TX / RX, Bluetooth module, 115200 8N1; received by DMA (DMA1 channel 6, circular): with the receive interrupt, bytes were lost to overruns |
| PA4 | Cell precheck reading (about cell / 21, around VDDA / 2) |
| PA5 | Cell measurement reading (cell / 1.68) |
| PA6 | Balancer current (see below) |
| PA7 | Balancer DRAW PWM, TIM3_CH2 |
| PA8 | Balancer PUSH PWM, TIM1_CH1 |
| PA9 / PA10 | USART1 TX / RX, RS485 (Modbus, [docs/protocol.md](protocol.md)), 115200 8N1; received by DMA (DMA1 channel 5). No direction pin: stock sets up only these two |
| PA11 | Measurement circuit enable (high) |
| PA12 | Charge MOSFETs, high = on |
| PA15 | Passive buzzer, TIM2_CH1 PWM (partial remap) |
| PB0 | Discharge short circuit comparator, low = tripped |
| PB2 | Aux chip data in, soft UART 2400 8N1 |
| PB3 | Charge over-current comparator, low = tripped |
| PB5 | Discharge MOSFETs, LOW = on |
| PB6 / PB7 | I2C EEPROM SCL / SDA (bit-banged), 0x50..0x5f |
| PB12 / PB13 / PB14 / PB15 | 74HC595 SER / RCLK / SRCLK / OE (active low) |
| PC15 | Heater (together with 595 bit 2) |

## 74HC595 outputs

Three chained 74HC595, bit-banged. Bit n is chip n / 8, output Q(n % 8).
The outputs must stay enabled (OE low): bit 0 holds the power on.

| Bit | Use |
|---|---|
| 0 | Power hold. The button powers the board only while pressed; the firmware sets this first thing. `poweroff` releases it |
| 1 | Precharge |
| 2 | Heater (with PC15) |
| 4 | Bluetooth module power |
| 6 / 7 | Measurement polarity, odd / even cells |
| 8 | Connects the balancer converter |
| 9 | Precheck mode (read PA4) |
| 10 | Measure mode (read PA5) |
| 11 + n | Balance tap n: cell n sits between taps n and n + 1 |

Others: unknown.

## Cell measurement

As the original (`task_SampleBalance`, `sample_cells`): PA11 high, then per
cell: polarity bit, 1 ms, + taps, precheck, measure mode, 1 ms, ADC (42
samples, sorted, mean of the middle third), taps off, polarity off.

    cell mV = raw * 1.68 * vref / 4096 * 1000

`vref` is the voltage calibration (EEPROM 0x24b, [docs/settings.md](settings.md)).
Selecting a cell feeds about 3 mA into the taps: a resistor ladder on the
balance connector gets lifted, so test with real cells.

PA11 high costs about 9 mA from the pack: on a 20 V lab supply, MOSFETs
off, the board drew 30 mA with it on all the time and 21 mA with it off
(the bootloader, which never sets it, ~20 mA while flashing). So it's on
only while something reads (`cells_begin()` / `cells_end()`): protection
for ~60 ms of every 500 ms, the balancer for its readings and bursts, off
while it waits a slice. The CPU's own share is small in comparison: the
3.3 V comes from a switching regulator, so `make SLEEP=1` (WFI when idle)
saved ~2 mA at 20 V.

## Active balancer

A supercapacitor shuttle (2.7 V, 10 F) on the same tap switches as the
measurement: select the cell (polarity + taps), set 595 bit 8, then

- **DRAW**, cell into the capacitor: PA7 PWM, 300 kHz, up to 95 % duty.
  Used on the highest cell.
- **PUSH**, capacitor into the cell: PA8 PWM, 120 kHz, up to 80 % duty.
  As stock 15.41 and V21.02; this firmware uses 300 kHz on the 100 A board.
  Used on the lowest cell.

Current: PA6, `raw * 3000 / 4096 - idle` in mV; draw reads negative, push
positive. The original compares this with setting 18 (max balance
current, 300..600) as is: 1 mV = 1 "mA". It isn't the real current: the
cell wire carried (clamp meter, draws):

| PA6 mV | 400 | 600 | 800 | 918 | 1200 | 1300 |
|---|---|---|---|---|---|---|
| cell mA | 100 | 170 | 220 | ~305 | 420 | 470 |

Fit: mA = 0.416 * mV - 81 (`balance_real_ma`), within ~15 mA but at 800.
The status and the app's balance current show it, and setting 18 is real
cell mA here: `max_ma()` turns it into the PA6 limit with the inverse,
mV = (mA + 81) / 0.416, at most 1600 mV (~585 mA). The control stays in
PA6 mV. The original uses setting 18 as PA6 mV, so its 600 limit is about
170 mA real; the board is rated 0.4 A (BD**4A**: 0.4 A balancing, JK's
naming).

PA6 idles at about 2020 mV and the ADC reads 0..3000 mV, so a push
(positive) can only read up to about +980, a draw down to about -2020.
Over that the reading is stuck: with a limit above ~980 a push never sees
it, ramps to full duty and runs unregulated (the push MOSFET glowed). So
each burst caps its limit at the room left minus 50 mV, and a clipped
reading counts as over the limit. The original's maximum of 600 never gets
there.

**Push interlock (hardware).** A 3PEAK 393A comparator, channel B, has the
capacitor on IN- (pin 6) and a ~920 mV reference on IN+ (pin 5). Below the
reference its open-collector output (pin 7) lets go, a pull-up turns on a
SOT-23 transistor that clamps INB (pin 4) of the TPM27524 gate driver
("M524") low. PA8 reaches INB through 1 kΩ, PA7 goes to INA unclamped. So
there's no push while the capacitor is under ~0.92 V; a push on an empty
capacitor reads 0 mA. The 393's channel A (likely the upper limit) is
untraced. Both 393s and the M524 run from 10 V.

**How the original runs it** (BD6A24S8P 19.04: `FUN_0800c56e` draw,
`FUN_0800c738` push, `FUN_0800c476` conditions, `FUN_0800bde8` picks
cells about every 5 s by plain max / min; this board's 15.41 has the same
code at `0800be1a`, `0800bfe4`, `0800bd22`, `0800b6c0`). No balancer task:
the sampling loop (`FUN_0800c1cc`) runs the draw while it has the highest
cell selected and the push on the lowest, a 1 s slice each pass. The
balance current it reports (frame 02 at 170) is the last PA6 change in mV
taken for mA, not the real current: running stock, the app showed ~400
where a clamp meter read ~220 mA.

- one direction at a time, in 1 s slices; duty and a saturation count
  carry over between slices
- every 10 ms: duty up while under the current limit, down while over
- "full" (draw) or "empty" (push): duty at maximum and the current under
  half the limit for 11 steps. Only then it switches direction
- no capacitor voltage limit in software
- runs while: balancer switch (setting 30) on, highest - lowest >= trigger
  (5), highest >= start voltage (33), lowest < cell OVP (3), over the
  first cell-count (27) cells; current limit = setting 18
- and only while no balance wire is abnormal and every cell reads
  600..4800 mV (system alarm bits 0 and 2; [docs/protocol.md, "Wire
  resistance"](protocol.md#wire-resistance))
- the cell pick also times the power-off voltage (setting 10): the lowest
  cell at or under it for 60 s with |current| <= 1000 mA (19.04: 500) and
  it logs history event 2 and switches the board off. This firmware does the same
  in the protection task

**This firmware picks the cells differently** (`firmware/balance_pick.h`). Measured
here with the balancer idle, a cell reads ±1.1 mV (sd): one round of 8
equal cells spreads 3–4 mV by noise alone, so with a 3 mV trigger the
original's single max / min balanced for ever, drew from every cell in
turn and pushed into cells it had just drawn from (a drawn cell reads ~2 mV
low for a few seconds), while the one really low cell (5.5 mV) was never
pushed into. This firmware:

- averages every cell over its last 8 readings, one each 1 s slice: the
  round the protection reads between two slices, not a second one of its own
  (~0.4 mV left; equal cells then spread ~1.1 mV)
- keeps the draw source (lead) until another cell averages 2 mV over it,
  the push target until another is 2 mV under it
- draws in turn: before a cycle's first draw it takes the lead and every
  cell within the board's reading noise of it (`BOARD_CELL_NOISE_MV`,
  3 mV) in the upper half of the spread, and draws one 1 s slice from each
  in turn, carrying on across cycles; the group stays until the capacitor
  is empty. One cell at a time is all the tap switches allow
- doesn't push into a cell drawn from since the capacitor was last empty,
  nor into the group, nor draw from one pushed into since it was last full
- a draw ends at a full capacitor or at the piece (`bal piece`, adaptive)
- starts at the trigger, stops under the trigger − 2 mV, but at least
  the reading noise + 1 mV (4) and at most the trigger: a trigger of 4
  starts at 4 and stops under 4, one of 8 stops under 6. The original has
  no gap: it balances while the spread is at or over the trigger.
  When the spread looks done under load it checks at rest: 4 s without a
  burst, then 8 readings 0.5 s apart; going on, it checks again after 60 s
- the direction still switches on "full" and "empty", as the original

Measured here: 60 s of draw at 400 mA (PA6) took the capacitor from 0.7 to
2.1 V, 30 s of push from 2.1 to 1.6 V. 0.7 to 0.92 V takes about 5.5 s of
draw, so short bursts never push.

The capacitor also charges slowly while the balancer is idle (not
explained yet; maybe from the cell measurement selecting taps).

## Current and temperatures: the aux chip

A separate chip sends a 32-byte frame about once a second on PB2 (soft UART
2400 8N1, input with pull-up): `55 AA`, ..., byte 30 = `0x03`, byte 31 =
sum of bytes 0..30.

What is known of the chip itself (from the board, not identified yet):

- TSSOP-16, marked `F2` / `0320AA` (or `C820AA`; a short device code and
  a lot / date code, no maker's logo). No match found for the marking.
- It sits right at the shunt: two `R001` resistors (1 mΩ each, in
  parallel 0.5 mΩ). At 155 mA, the smallest current it reads, that's
  ~0.08 mV across the shunt.
- Next to it, 5 through-hole pads in a row at the board edge: most likely
  its programming header (5-wire programmers: VDD, GND, data, clock, reset
  or VPP; not probed).
- It sends ready-made values (NTC resistances in ohms, current counts per
  direction), so it's a programmed MCU with an ADC and a PGA or a
  current-sense front end, not a plain converter. A guess, unconfirmed: a
  BMS MCU like Holtek's HT45F85xx / 86xx (built-in PGA and ADC for shunt
  sensing).
- Not to be confused with the two SOP-8 chips near the buzzer: a 3PEAK
  `TP…4832…` (marking partly unreadable; 3PEAK makes op-amps and
  comparators) and a `BL7221CAH` (unknown).

To confirm which pin is the UART: PB2 (STM32 pin 20) traced to it, or a
scope on its pins (2400-baud bursts once a second).

| Offset | Content |
|---|---|
| 2 | u16 charge current, raw |
| 4 | u16 discharge current, raw |
| 6 | i16, unknown (the original copies it while current flows) |
| 8 / 12 / 16 / 20 | i32 NTC resistance, ohms: T1..T4 |
| 24 | i32 NTC resistance, ohms: MOS |
| 28 | u8, unknown |

- Current (BD6A `FUN_08014524` / `FUN_08014248`): the larger of charge and
  discharge counts (the original: under 2 counts = 0; this firmware keeps 1).
  This board: `77.5 × counts + 131` mA, each count's middle; 1 count is
  200 mA (it starts at ~153 mA: 151 flickers 0 / 1, 155 holds; no current
  holds at 0), so the board reads nothing under ~155 mA
  (`BOARD_CURRENT_MIN_MA` 160, board.h). Measured with a meter and
  `aux watch`, stepping 0.30..1.15 A: every step from 2→3 (~0.325 A) to 12→13
  (~1.10 A) lands 77.5 mA after the last, within the 50 mA resolution of
  the sweep; 24 counts at 2.0 A (a plain 80 a count read 0.88 and 1.92).
  Discharge assumed the same, not measured yet. Then times the
  calibration factor (`cal current`, app command 0x67, EEPROM 0x380). The
  BD6A uses 40 a count for charge, 80 for discharge, no offset, and its
  factors at EEPROM 0x250. 15.41 has two u16 factors there instead
  ([docs/settings.md](settings.md)), 961 and 962 of 1000 on this board: at 80 mA a
  count that is 76.9, about the 77.5 measured. This firmware doesn't use them, the
  measured scale already has this board's deviation in it.
  A count is ~77 mA: a steady current reads up to ±39 mA off, and that
  error adds up in the SOC until the next full or empty.
- Temperatures: B 3950, 10 kΩ at 25 °C, as the original. The original
  reports 2 battery sensors (BD6A RS485 field 0x86, no setting for it);
  missing sensors read -200.0 °C.

Received by interrupts (EXTI2 start bit, TIM4 samples each bit), above
FreeRTOS's syscall priority so critical sections don't shift the sampling.

## MOSFETs and protection comparators

From the original's `MosCtrlC` / `MosCtrlD` tasks:

- charge PA12 (high = on), discharge PB5 (low = on)
- precharge (595 bit 1): the original turns it on for the precharge time
  before the discharge MOSFETs. This board has no precharge circuit: this firmware
  pulses the discharge MOSFETs instead, for the discharge precharge time
  (setting 67), then switches them fully on (`firmware/precharge.h`,
  `board_precharge()` in `firmware/models/JK_BD4A8S4P/board.cpp`). Measured: the gate
  lags PB5 by ~13 µs and rises / falls in ~5 µs to ~11 V, so pulses under
  ~20 µs don't conduct; 30 µs every 2 ms for 5 s took an idle car
  inverter's input to 29.6 V of a 30.4 V pack, with no comparator trips
  and no MOS heating
- discharge on while charging: when discharge is blocked (a fault, or the
  discharge switch off) but the pack charges at over 1 A (here: 0.5 A), the original
  switches the discharge MOSFETs on anyway, without precharge, so the
  charge current doesn't heat their body diodes; not after a short
  (alarm bits 7 / 14). This firmware does the same in auto mode, and switches off
  again under 0.25 A (the original: at 1 A)
- charge on while discharging, the mirror: charge blocked (a fault, the
  charge switch off, or here: the charge limit) but the pack discharges at
  over 1 A (here: 0.5 A), so the charge MOSFETs go on for the load current. Same
  conditions and thresholds
- temperature sensors: one reading under 200 Ω or over ~900 kΩ is missing
  (left out of the protections; alarm bit 22). The app's "Disable Temp.
  Sensor" switch (switch word bit 1) leaves the battery sensors out
  altogether: no temperature protections, shown as not fitted. The
  original drops the MOS sensor too; this firmware keeps it, for the MOSFETs
- heater: 595 bit 2 and PC15 together
- PB0 short circuit, PB3 charge over-current: hardware comparators, low =
  tripped. Their edges at power-up are spurious: the firmware enables the
  interrupts 500 ms after start

What the original 15.41 does on a trip (`FUN_0800a788` / `FUN_0800ae34`
in the interrupts, `FUN_0800a4ba` / `FUN_0800ab96` after), and this firmware with it:

- Filter: the line has to stay low for the SCP delay (setting 32, µs;
  the charge comparator half of it), or it's a glitch and ignored. The
  part under 1 ms is waited out in the interrupt (two high reads in a
  row: a glitch), the whole ms after it one at a time (here: the FreeRTOS
  tick hook; a high read: a glitch). Then the MOSFET goes off.
- Alarm: short circuit system alarm bit 14 (event 0x23), charge
  comparator bit 7, "charge short current" (event 0x17).
- Recovery: after the SCP recovery time (setting 17) for both (event
  0x24 / 0x18). The original only waits; this firmware also waits for the line to
  be high again.
- Short circuit, repeated: a trip within 0.5 s of the last recovery is a
  repeat. At the 4th repeat (the 5th short in a row) the discharge switch
  (setting 29) goes off and is saved, with system alarm bit 24 "SCP
  release failed" (event 0x42), until the switch is turned on again (the
  app's discharge switch). The charge comparator has no such count.

The comparator interrupts sit under the aux receiver's priority, since
the filter busy-waits in them.

## Bluetooth

BK3432 module on USART2, a transparent bridge. It takes one connection at
a time, and stops advertising while a stale BlueZ connection hangs on
(`bluetoothctl disconnect <address>`). Powered by 595 bit 4. Notifications
come in 128-byte chunks on a Linux host.

The original talks AT to it (BD6A `FUN_08002308`, `FUN_08002370`, the
Bluetooth task at 0x08003d70): at start `AT\r\n` (twice, 100 ms each,
`OK` = no phone connected; no answer: 10 beeps), then `AT+NAME<name>\r\n`;
while no phone is connected, `AT` again every loop; every 3 minutes the
module off for 1 s; power save keeps it off.

Switched off and on alone (power save), the module lets the JK app
connect but passes none of its data until the MCU has sent it something:
the first app connection then fails, a later one (or one from
`ble-console` first) works. Not after a full power cycle. So 300 ms
after power save ends the firmware sends `AT\r\n`, as the original;
no answer came back in the test, but the app then connects first time.
This firmware also names it as the original: `AT`, then on an `OK` `AT+NAME<name>`
(the device name; at boot, at module power-on, after the app renames it;
`ble.cpp`).
While the module is off, PA2 / PA3 are pulled down (no feeding it through
its RX pin).
