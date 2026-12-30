# openjk-bms

Open firmware for JK BMS boards. **Unofficial: not affiliated with or
endorsed by JK (Jikong).**

It runs on two boards, both 8 cells with an active balancer:

| Board | Model (`MODEL=`) | MCU it runs on |
|---|---|---|
| 40 A, JK-BD4A8S4P | `JK_BD4A8S4P` | STM32F103C8T6 with 128K flash, 20K RAM (a replacement for the original) |
| 100 A, JK-B1A8S10P, HW V21F | `JK_B1A8S10P` | Geehy APM32F402CBT6, 128K flash, **32K RAM** |

16 MHz crystal, running at 72 MHz. libopencm3 + FreeRTOS. Reverse-engineered
from the original firmware (BD6A24S8P V19.04 and 15.41 for the 40 A board,
V21.02 for the 100 A) and the official app.

# Why this firmware

It works with the official JK app as the stock firmware does, and adds what
that one doesn't have:

- **Charge threshold: no floating for lithium.** Lithium cells shouldn't be
  held at full by a charger that stays connected. This stops charging at a
  SOC (say 80 %) or at a highest cell voltage, and starts again only at a
  lower one; in between the pack rests, whatever the charger does.
- **A better balancer.** Picks cells by averaged readings, not by noise;
  shares the work over all the highest and lowest cells; adapts the amount
  to the cells; can run only while charging, idle or discharging; can be
  forced on by hand. Details under ["What it does now"](#what-it-does-now).
- **Precharge by PWM, on boards with no precharge circuit.** The discharge
  MOSFETs are pulsed (30 µs every 2 ms) for the precharge time before they
  switch on, so an inverter's input capacitors charge gently instead of
  with a spark or a short circuit trip.
- **Calibration by points.** The current by a table of up to 16 points per
  direction, against a clamp meter, instead of one factor for the whole
  range. It feeds the display, the SOC and the protection.
- **Closer SOC.** The board's own consumption is counted out, and the SOC
  and the discharged total can be set by hand (a board swap).
- **An extended protocol.** Much of this is more than the official
  app can show or set. Extra commands, over the same Bluetooth link, give
  an app the charge threshold, the balance mode and forced balancing, the
  cells being balanced right now, and the current calibration. The stock
  app doesn't notice them. An alternative app that uses them will be
  published soon; the protocol is open to any other
  ([docs/protocol.md, "Extensions"](docs/protocol.md#extensions)).
- **A console over Bluetooth.** Live status, log, calibration and every
  setting, with no probe and no opening the pack ([docs/console.md](docs/console.md)).
- **Its own bootloader, with a way back.** Updates go over Bluetooth, the
  bootloader's own too. It checks the whole image before it starts it; after
  a failed or cut update it stays there and takes another. If a flashed
  firmware turns out bad, hold the power button at start, connect and flash
  a good one: the pack stays closed (["If something goes wrong"](#if-something-goes-wrong)).
- **Nothing hidden.** The source, the hardware notes and the tests are all
  here, and the firmware runs in QEMU with an emulated board (QEMU
  branch with the boards will be published later).

# Before you flash

- **Check the MCU: read the marking on the chip.** The firmware is tested on
  real boards of both kinds: the 40 A with an STM32F103C8T6 (20K RAM), and
  the 100 A with an APM32F402 (32K RAM, hardware version V21F). The 100 A
  board also comes with another chip: V21H boards have a 20K RAM one
  (HK32F103CBT6A): build with `MCU=HK32F103CBT6A`. That build passes the
  tests in QEMU with 20K RAM, but is untested on a real board. The default
  build needs 32K and won't start there.
- **Better to replace the MCU than to flash the original one.** Solder in a
  new chip, flash that, and keep the original, with the stock firmware in
  it, as a spare: flashing this one erases the stock firmware, and the original
  chip is the sure way back. The new chip needs 128K flash; for the 100 A
  board take one with 32K RAM, the tested kind (20K: untested, as for V21H above).
- **Build for your board:** the default is the 100 A one, the 40 A needs
  `MODEL=JK_BD4A8S4P` in every `make` below, the bootloader's too.
- **Save the BMS's data before anything else, still on the stock firmware:**
  name, serial number, passwords, settings, cycles. It only reads, over
  Bluetooth:

      tools/jk-info-save.py -a <address>

  What is lost if you flash without a backup: [docs/update.md, "Before
  replacing the stock firmware"](docs/update.md#before-replacing-the-stock-firmware).
- **Then the whole EEPROM, with the read-only build.** The EEPROM is on the
  board, not in the MCU: it holds the stock settings and calibration, and the
  normal firmware writes to it. `READONLY=1` builds a firmware made for this:
  it never writes the EEPROM and switches nothing (no MOSFETs, no balancer,
  and no protection either: don't use the pack with it). Flash it over the
  probe first, save, then send the normal one over Bluetooth:

      make -C firmware READONLY=1 full      # + MODEL=, MCU= for your board
      # flash firmware/jk-bms-full.bin at 0x08000000 (the original MCU: full erase first, below)
      tools/eeprom-save.py eeprom-stock.bin -a <address>
      make -C firmware                      # the normal build, same MODEL=, MCU=
      tools/ble-update.py -a <address> firmware/jk-bms.bin

  Keep the file: `tools/eeprom-restore.py` puts it back.

# Flash it over SWD, or not at all

The first time, the bootloader and the firmware go in with a debug probe,
over SWD, best into a new MCU. The pads on the 100 A board:
[docs/jk-b1a8s10p.md](docs/jk-b1a8s10p.md#swd-pads).

**If you can't do that, don't flash this firmware.** Without SWD there is no
way to repair a board that doesn't start. Later updates go over Bluetooth,
no probe needed.

## The original MCU: full erase first

The original MCU is read protected (RDP level 1): the probe can't read its
flash, nor write it as it is. The protection only comes off together with a
full erase of the flash, so **the stock firmware is gone for good** at this
step, and there is no way to read it out first. The EEPROM isn't touched. A
new, blank MCU doesn't need this.

The stock firmware also switches the SWD pins off when it starts, so a probe
can't just attach to it. It has to connect under reset, before the firmware
runs: **wire the `rst` pad too**, besides `io`, `clk` and `gnd`, and tell the
probe to use it (`connect_rst`).

With a Black Magic Probe (`/dev/ttyACM0`):

    arm-none-eabi-gdb -nx -batch \
        -ex 'target extended-remote /dev/ttyACM0' \
        -ex 'monitor frequency 100k' \
        -ex 'monitor connect_rst enable' \
        -ex 'monitor swdp_scan' \
        -ex 'attach 1' \
        -ex 'monitor option erase' \
        -ex 'kill'

`monitor option erase` erases the option bytes and writes the "not
protected" key; the chip then erases its whole flash by itself. It prints
the option bytes afterwards, `0x1FFFF800: 0x5AA5` is the key.

Then **take the power off the MCU and put it back**: the new option bytes
count only from the next start. With the stock firmware gone the SWD pins
stay on, and the probe attaches without `rst`.

## Flash both

The bootloader and the application after it ([docs/update.md](docs/update.md)), with the same
`MODEL=` and `MCU=` for both:

    make -C bootloader bmp   # Black Magic Probe, /dev/ttyACM0, 100 kHz
    make -C firmware bmp
    make -C firmware flash   # or: ST-Link via openocd

`firmware/openocd.cfg` forces the flash size to 128K, the chip reports 64K.

# Docs

| Doc | |
|---|---|
| [docs/hardware.md](docs/hardware.md) | Pins, 74HC595 outputs, cell measurement, balancer and its interlock, aux chip (current, temperatures), MOSFETs |
| [docs/jk-b1a8s10p.md](docs/jk-b1a8s10p.md) | The 100 A board: what differs from the 40 A one |
| [docs/settings.md](docs/settings.md) | EEPROM layout, settings with ranges |
| [docs/protocol.md](docs/protocol.md) | JK Bluetooth protocol: commands, acknowledgement, frames, as the original does it |
| [docs/console.md](docs/console.md) | Bluetooth console commands, protection |
| [docs/update.md](docs/update.md) | Firmware update over Bluetooth: bootloader, flash layout, protocol |
| [docs/qemu.md](docs/qemu.md) | The firmware in QEMU: a generic STM32F103 machine, the console on a pty |

# Build

    git submodule update --init           # once
    make -C libopencm3 TARGETS=stm32/f1   # once
    make -C firmware                      # MODEL=JK_B1A8S10P (100 A), the default; 40 A: MODEL=JK_BD4A8S4P
    make -C firmware MCU=HK32F103CBT6A    # another MCU than the model's own (below)
    make -C firmware SLEEP=0              # no CPU sleep, for a debug probe
    make -C firmware HWSCAN=1             # with the hardware-finding commands
    make -C firmware full                 # + firmware/jk-bms-full.bin: bootloader and app, one image

`SLEEP=1` (the default) lets the CPU sleep (WFI) whenever no task runs,
until the next interrupt: less current from the pack. A probe may not attach
to a sleeping core: `SLEEP=0`, or `make bmp BMP_RST=1` (connect under
reset). `status` shows which build runs and how much of the time the CPU
sleeps.

`HWSCAN=1` builds in the console commands for finding hardware (`scan`,
`i2cscan`, `pin`); left out by default, they take ~4 KB of flash and
~0.8 KB of RAM.

A model is a directory, `firmware/models/<model>/`:

- `model.h`: the settings table (ranges, defaults, order checks, the app's
  commands and fields), the device info strings and the app's flags.
  `firmware/settings.h` works the rest out of it at compile time and
  checks it; `make -C firmware docs` writes its table to
  [docs/settings.md](docs/settings.md)
- `board.h`: the pins, and the cell taps: `BOARD_CELLS` (how many cells the
  board can measure and balance, up to 32) and their 595 bits. The pack's
  own count is setting 27, up to that
- `board.cpp`: what the board does its own way (now: how it precharges)
- `model.mk`: the model's build options, its default `MCU` among them

The MCU is `MCU=<name>`, `firmware/mcu/<name>/chip.h`: its flash and RAM
(base, size; the flash page size). The flash layout (`firmware/update.h`,
[docs/update.md](docs/update.md)) and the linker scripts of the firmware and the bootloader
are made from it. Build both with the same `MCU` (`make -C firmware full`
does):

| `MCU=` | RAM | |
|---|---|---|
| `STM32F103C8T6` | 20K | default for `JK_BD4A8S4P` |
| `APM32F402CBT6` | 32K | default for `JK_B1A8S10P` (V21F) |
| `HK32F103CBT6A` | 20K | `JK_B1A8S10P` V21H; only run in QEMU |

The bootloader refuses a firmware whose stack is outside its own MCU's RAM,
but only once it's written: the board then stays in the bootloader until
the right one is sent.

# Test

    make -C firmware test               # host tests, on the PC (g++)
    make -C firmware/test run T=ocp     # only those named *ocp*

`firmware/test/` builds the real protection, precharge and power-off code
(and the generated app tables) for the PC, against fakes of the hardware
(`fakes.h`: MOSFETs, aux chip, cells, EEPROM, log) and a simulated FreeRTOS
(`sim.h`: the tasks take turns on a millisecond clock, deterministic). Each
test runs in its own process, so the firmware's state starts fresh.
`TEST_VERBOSE=1` shows the firmware's log as it runs.

`tests/qemu` runs the whole firmware on an emulated board ([docs/qemu.md](docs/qemu.md)).
It needs a QEMU with the board machines: upstream QEMU doesn't have them.
Its repository, with a branch for these tests, will be published later;
until then these tests can't run elsewhere. The host tests above need only
a C++ compiler.

# Update

The first time goes [over SWD](#flash-it-over-swd-or-not-at-all). From then on over Bluetooth
([docs/update.md](docs/update.md)):

    tools/ble-update.py -a <address> firmware/jk-bms.bin
    tools/ble-update.py -a <address> --bootloader bootloader/bootloader.bin   # ~0.2 s at risk

# If something goes wrong

A firmware that doesn't start, hangs or can't be reached: the bootloader
takes a new one over Bluetooth, no probe needed.

1. On the PC, start the update first. It keeps trying until the bootloader
   answers:

       tools/ble-update.py -a <address> --wait 600 firmware/jk-bms.bin

2. If the board is on, switch it off: hold the power button until the beep,
   let go.
3. Press the button again and keep holding, about 3 s, until the beep. Let
   go: the board is in update mode, and the update starts by itself.

Update mode waits 60 s for the tool, then starts the firmware again. With no
valid firmware (an update cut half way) the board goes into it at every
start by itself, and waits 10 minutes.

If a hung firmware doesn't react to the button, wait: the bootloader's
watchdog resets it, and after 3 failed starts in a row update mode opens by
itself for 60 s (two short beeps), again every 2 to 3 minutes. Keep the tool
running meanwhile.

In update mode the MOSFETs and the balancer are off, and nothing protects
the pack or measures it. The probe is only needed if the bootloader itself
is damaged: a power loss in the ~0.2 s while it's being replaced. More
in [docs/update.md, "Recovery"](docs/update.md#recovery-without-opening-the-pack).

# What it does now

- **Power:** the button powers the board only while pressed; the firmware latches it
  on first thing (595 bit 0). Holding the button 3 s (a beep, then let go)
  or `poweroff` releases it, and so does the lowest cell at or under the
  power-off voltage (setting 10) for 60 s with the pack current within ±1 A,
  as the original, and so does smart sleep (the app's "Smart Sleep"
  switch: the lowest cell at or under the smart sleep voltage, current
  under 0.16 A, what the board can read (the original: 0.5 A), for the smart sleep time; the app shows the countdown).
  A short press toggles powersave: the Bluetooth
  module off (one low beep) or back on (two short beeps). Three rising beeps at
  start.
- **Cells:** measured as the original does it; the protection task reads them every
  500 ms.
- **Current and temperatures:** from the aux chip (current ~77.5 mA a
  count on the 40 A board, ~43 on the 100 A when charging; T1, T2, MOS).
- **Protection:** OVP / UVP, over-current, short circuit, temperatures, and the
  switch settings, from the EEPROM. As the original, the MOSFETs follow the
  charge / discharge switches unless a fault blocks them (`prot auto off` for
  manual tests).
- **Active balancer:** the original's hardware control and conditions
  (balancer switch, trigger, start voltage, no abnormal wire, every cell at
  600..4800 mV), and more than the original does
  ([docs/hardware.md, "Active balancer"](docs/hardware.md#active-balancer)):
  - Picks cells by their average over 8 readings, not a single one, so it
    doesn't chase the readings' noise. Doesn't push into a cell it has just
    drawn from, or the other way round.
  - Takes turns: draws from all the highest cells and pushes into all the
    lowest, 1 s each, instead of one cell every time.
  - Stops properly: a gap between start and stop, checked with the cells at
    rest. The original has none and can balance for ever on noise.
  - Adapts how much it moves per cycle to how the cells react: big cells get
    full capacitor loads, small ones little pieces (`bal piece`).
  - Can run only while charging, idle or discharging, or any mix of them
    (`bal mode`; default: always, as the original).
  - Forced balancing: start and stop it by hand, whatever the switch, trigger,
    start voltage and mode say (`bal force`); the cell and wire checks and
    the current limit still hold.
  - Real current: the max balance current setting and the current in the app
    are real cell mA (clamp-meter fit), not the original's PA6 millivolts.
  - 100 A board: pushes at 300 kHz instead of 120; 56-57 % of the drawn
    charge comes back instead of 52 %.
- **Wire resistance:** scanned at power-up as the original (a draw at the
  max balance current per cell), and again when the cells or the cell
  count come right; shown in the app as the original's number, to compare
  with a stock BMS (not real milliohms, see [docs/protocol.md](docs/protocol.md)). Cell readings subtract pack
  current x each cell's wire resistance setting.
- **Charge limit (set on the console or by the extended protocol):** `prot limit 80 60`: at 80 %
  SOC it sets the charge switch off (the app shows it), at 60 % on again.
  Or on the highest cell: `prot limit mv 4100 4000` (5 s at or over
  4100 mV: off; 30 s at or under 4000: on). One kind at a time. The
  app's charge switch set on by hand under 80 % (between, or under 60 %)
  charges to 80 % and off; set on over 80 %, it charges to full. Set off
  by hand, it stays off (under 60 % too).
- **Alarms in the app:** abnormal balance wire, cell count not equal to
  the settings.
- **Official JK app (Android and iPhone):** connects and shows live data and
  settings; settings, switches, names and passwords can be changed from it.
- **Bluetooth console:** on the same link as the app ([docs/console.md](docs/console.md)).
- **Watchdog:** from 60 s after reset, the MCU resets if the protection
  task stops feeding it for ~10 s (a stuck task or interrupt). Started
  late so that a firmware that fails early can still be replaced. Paused
  while a debug probe halts the core; the bootloader feeds it too.

- **SOC:** charge counting, set to 100 % / 0 % at the SOC 100 % / 0 %
  voltages, kept in the EEPROM (`firmware/soc.h`). As the original, 100 %
  only once full (the highest cell at the 100 % voltage while charging):
  until then counting up stops at 99 %. As the original, the
  full capacity is learned (from an empty, the charge until full within
  24 h, at most nominal) and shown in the app; writing the nominal
  capacity resets it and the SOC (from voltage), as does a cell count
  change. The board's own use (600 mW, 200 mW with Bluetooth off; `soc
  self` to set) is counted out. Cycles: the charge discharged in all / the
  nominal capacity.

- **System log in the app:** power on, power-offs and why, protection trips and
  releases, switches, presets, in the EEPROM as the original's (50 records,
  records the stock firmware left stay); times on a run clock that keeps
  counting across power-offs. The app's clock is kept from each connection.

Not yet: factory reset from the app, heater control.

# Tools

- `tools/ble-console`: the Bluetooth console (`-s <tty>`: on a serial line).
- `tools/qemu-board.py`: the firmware in QEMU, on the emulated board ([docs/qemu.md](docs/qemu.md)).
- `tools/jkqemu.py`, `tests/qemu`: the board in QEMU from Python; `pytest tests/qemu` runs protection, measurement, balancer and EEPROM scenarios.
- `tools/ble-bridge.py`: the PC as the Bluetooth module, for the JK app to reach the firmware in QEMU (`qemu-board.py --ble`).
- `tools/freertos-gdb-proxy.py`: FreeRTOS tasks as gdb threads (QEMU or the Black Magic Probe).
- `tools/ble-update.py`: firmware update over Bluetooth, the bootloader's too
  (`--bootloader`, [docs/update.md](docs/update.md)).
- `tools/jk-info-save.py`: saves a BMS's name, serial number, passwords,
  settings and cycles over Bluetooth, from the stock firmware too. Only reads.
- `tools/eeprom-save.py` / `tools/eeprom-restore.py`: the EEPROM (settings,
  calibration, SOC, system log) to a file and back, over Bluetooth. The
  stock firmware rewrites settings its own way, so save before trying it
  and restore after coming back:

      tools/eeprom-save.py eeprom.bin -a <address>
      tools/eeprom-restore.py eeprom.bin -a <address> --dry-run   # what differs
      tools/eeprom-restore.py eeprom.bin -a <address>

  Restore writes only what differs, keeps the EEPROM as it was in
  `eeprom.before-restore.bin`, checks, then reboots the BMS. It needs a
  firmware with `eeprom write`. The files hold the board's names and
  passwords: keep them out of git.
- `tools/jk-cal-current.py`: current calibration over Bluetooth: walks the
  charger through a range (`--start --end --step`, A), then any extra
  currents you set, and writes a counts → mA table to the BMS (EEPROM, or
  `--factory`: the MCU flash's last page, kept by firmware updates).
  `--save` / `--load` keep the measured points.
- `tools/jkbms-pack.py`, `tools/jkbms-unpack.py`: pack and unpack `.jkbms`
  update files.
- `tools/buzzer-probe`: tone on one pin at a time, found the buzzer.
- `tools/uart-sniff`: edge counts and shortest pulse per pin, found PA3.
- `tools/uart-capture`: USART2 receive-only capture of what the app sends.

# License

MIT ([LICENSE](LICENSE)), for this project's own code. The third-party parts
keep their own licenses:

| Part | License |
|---|---|
| `FreeRTOS/` | MIT |
| `libopencm3/` (submodule) | LGPL-3.0-or-later; linked into the firmware and the bootloader, so it applies to binaries you pass on |
| `firmware/printf/` | BSD style, in the files |

No warranty: a BMS protects a
battery that can burn, you flash this at your own risk.
