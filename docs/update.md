# Firmware update over Bluetooth

The board runs a bootloader of its own (`bootloader/`), which takes a new
firmware over the Bluetooth module. No probe and no opening the pack, once
the bootloader is on.

## Flash layout

| Address | Size | |
|---|---|---|
| 0x08000000 | 8 KB | Bootloader (about 4.5 KB used, at most 6 KB) |
| 0x08002000 | up to 119 KB | Application (`firmware/`) |
| 0x0801FC00 | 1 KB | Factory calibration (`firmware/calib.cpp`), the last page: neither an image nor the bootloader writes it |

The addresses and sizes come from the MCU's `firmware/mcu/<mcu>/chip.h`
(`make MCU=`) and the bootloader's 8 KB (`BOOT_SIZE`); `firmware/update.h`
builds the layout on it, and both linker scripts are made from that
(`*.ld.in`, into `bin/`).

The bootloader's code has to fit its first 6 KB (`BOOT_CODE_MAX`; the link
fails past it), so it uses the registers directly and has a small vector
table of its own.

Nothing else is kept in flash: the update flag is in backup register 1, the
settings, SOC and calibration are in the EEPROM ([docs/settings.md](settings.md)).

## Before replacing the stock firmware

The stock firmware is copy protected: it is tied to the chip it was
installed on, and a copy of it doesn't run on another one. Flashing this
firmware over it can't simply be undone. So better solder in a new MCU and
keep the original one, untouched, as the way back.

Whichever way, first save what the BMS says about itself. This works with
the stock firmware, over Bluetooth, and only reads:

    tools/jk-info-save.py -a <address>

It writes the name, serial number, passwords, first-on date, user data, all
settings, the cycles and the SOC to a `.json`, and the settings and device
info to a `.jkcfg` as the JK app exports them. The files hold the
passwords: keep them private.

### Flashed without a backup: what is lost

| What | Where it was | |
|---|---|---|
| The stock firmware | MCU flash | Lost |
| The event history of the stock firmware | MCU flash | Lost, all or in part |
| The factory data: the MCU's own copy of a serial number, and what ties the stock firmware to the chip | MCU flash, the bootloader's area | Lost when the bootloader was replaced or the chip erased: then even an original firmware file doesn't run on it. Kept when only the application was flashed over the stock bootloader |
| Cycles and SOC as the stock firmware counted them | EEPROM | Not taken over: the cycles start from 0, the SOC from the cell voltage. `soc total <Ah>` and `soc remaining <N>%` on the console set them |
| Name, serial number, passwords, first-on date, user data | EEPROM | Kept, and shown as before |
| Settings, voltage calibration | EEPROM | Kept and used, until changed |

The EEPROM is a chip of its own on the board, so replacing the MCU doesn't
touch it either. With an EEPROM that is blank or replaced, the BMS reports
the model's defaults: a serial number of zeros, the model as its name, the
passwords `1234` and `123456`. Only a backup has the real ones then.

The whole EEPROM, calibration included, can be saved once this firmware
runs (`tools/eeprom-save.py`), best with the `READONLY=1` build before the
normal one writes to it.

## How it works

1. The application gets JK command 0xFF (or the console's `update`),
   acknowledges it, sets `UPDATE_FLAG` in backup register 1 and resets. The
   Bluetooth module keeps its power and the connection stays up.
2. The bootloader starts at every reset. Without the flag and with a valid
   application it starts the application at once. Otherwise it holds the
   power on, clears the flag and waits for frames.
3. `tools/ble-update.py` erases, writes and checks the image, then boots it.

Valid application: its first word (stack pointer) points into RAM and its
reset vector into the application area. The bootloader keeps the first word
back and writes it only after the CRC32 of the whole image matched. An
interrupted update leaves no valid application, so the board comes back
into the bootloader at every reset and the update can simply be run again.

In update mode nothing else runs: no protection, no balancer; the MOSFETs
and the balancer are off. With no frame for 60 s it starts the application
again (if there is a valid one). Without a valid application it releases
the power hold after 10 minutes; the button brings it back.

## Use

    tools/ble-update.py -a <address> firmware/jk-bms.bin

It takes about half a minute. If it is interrupted, run it again: the
bootloader is still waiting.

The tool refuses an image not linked at 0x08002000, and one for another
board: it compares the model in the image with the board's before anything
is erased (`--force` flashes it anyway). It can't compare when the board is
already in the bootloader, and `make bmp` over the probe compares nothing.

`--port DEV` instead of `-a` does the same over a serial device on the
Bluetooth module's UART (USART2, 115200): QEMU's pty, or a USB-UART on the
module's lines.

The bootloader also takes an image over RS485 (USART1, 115200 8N1) by
checksum XMODEM, 128-byte blocks. There only the image's vectors and the
blocks' checksums are checked.

## Not over the stock bootloader

The first time goes [over SWD](#first-time-both-over-the-probe). The stock bootloader would take this
firmware too, but that isn't supported: the two together are not a tested
combination, without any guarantee, and there is no [recovery](#recovery-without-opening-the-pack) when a
firmware doesn't start. Getting such a board back needs SWD anyway.

## Recovery: without opening the pack

Three ways back to the bootloader when the firmware can't be asked over Bluetooth:

- **The watchdog from the first instruction.** The bootloader starts the
  watchdog (26 s at the LSI's 40 kHz, 17..35 s) before it starts the
  firmware. The firmware feeds it from its first protection pass, and
  after a minute sets its own 10 s (`firmware/watchdog.h`). So any hang
  ends in a reset, even one before `main`.
- **Rescue after starts that failed.** `BKP_DR1` counts starts:
  `0xb0nn`. The bootloader adds one before each start, the firmware
  clears it after running a minute and before a reset it means
  (`reboot`, the button). After 3 in a row (hangs, faults), the
  bootloader stays in update mode for 60 s (two short beeps), then tries
  the firmware again. So a broken firmware gives a window every 2 to 3
  minutes. A power loss clears the count.
- **The button held while it starts.** Held 3 s from power-on: a beep,
  then update mode (let go). A short press starts the firmware as usual,
  after the release. To get there from a running board: hold the button
  until the power-off beep, let go, then press and hold again.

In each case `tools/ble-update.py --wait 600 ...` keeps connecting and
asking until a bootloader answers, so it can be started before the
window. `HELLO` says why the bootloader stays: asked, no
application, rescue, button. In update mode the bootloader feeds the
watchdog too (the erase and CRC loops included).

QEMU: `stm32f103-soc.lsi-hz` (settable with `qom-set`) runs the watchdog
faster; tests in `tests/qemu/test_update.py`.

## First time: both over the probe

The SWD pads of the 100 A board: [docs/jk-b1a8s10p.md](jk-b1a8s10p.md#swd-pads). The original MCU is
read protected and needs a full erase first: [README.md, "The original
MCU: full erase first"](../README.md#the-original-mcu-full-erase-first).

The application no longer starts on its own from 0x08000000, so the probe
flashes both once:

    make -C bootloader bmp
    make -C firmware bmp

After that the application is updated over Bluetooth or the probe, and
[the bootloader too](#updating-the-bootloader-itself).

## Updating the bootloader itself

    tools/ble-update.py -a <address> --bootloader bootloader/bootloader.bin

The running bootloader takes the new one into an 8 KB RAM buffer (SELF, WRITE, FINISH:
flash isn't touched yet), checks the CRC32 and that it's linked at
0x08000000 (stack pointer in RAM, reset vector in the image), and on
INSTALL replies, turns interrupts off and calls `boot_self_install`
(`bootloader/self_install.cpp`, per chip: STM32F1 only for now, another
chip stops the build with `#error`). That function runs from RAM (`.ramtext`, copied with `.data` at every reset)
and uses registers only: it erases the 8 pages, writes the buffer, reads
it back (all of it again, up to 3 times), and resets. The build checks
that it stays in RAM and branches nowhere outside itself (`make` in
`bootloader/`, the `ramcheck` target).

For about 0.2 s there is no bootloader: a power loss or reset then leaves
the chip with nothing to start (the application is still there, but the
chip starts at 0x08000000), and only the probe brings it back. For the
board's developers, not users.

After the reset the application starts; the tool asks for the bootloader
again (0xFF), compares HELLO's CRC32 of the 8 KB with the file's (padded
with `FF`) and starts the application. The same bootloader again: it
says so and writes nothing.

## Protocol

Frames both ways, one request then one reply:

    B1 7E <cmd> <len> <payload> <crc16 lo> <crc16 hi>

CRC-16/CCITT (0x1021, init 0xFFFF) over cmd, len and the payload. A reply
has `cmd | 0x80` and the status as its first payload byte.

| Cmd | Request | Reply |
|---|---|---|
| 01 HELLO | | version, application address u32, maximum size u32, page size u16, application valid u8, CRC32 of the bootloader's 8 KB u32, why it stays u8 (0 asked, 1 no application, 2 rescue, 3 button) |
| 02 ERASE | size u32 | erases the pages for size bytes, the first page first |
| 03 WRITE | offset u32, data (even length, up to 236) | programs it, the reply repeats the offset; the same data again is accepted (retries). The host keeps up to 4 in flight |
| 04 FINISH | size u32, CRC32 u32 (zlib) | on a match writes the first word |
| 05 BOOT | | resets into the application |
| 06 SELF | size u32 (even, up to 8 KB) | a new bootloader into the RAM buffer (filled with `FF`): WRITE and FINISH then work on it. ERASE goes back to the application |
| 07 INSTALL | | after a good FINISH on SELF: replies, then rewrites the bootloader from the buffer and resets |

Status: 0 ok, 1 bad arguments (INSTALL: no checked bootloader), 2 not erased, 3 verify failed, 4 flash
error, 5 unknown command, 6 CRC mismatch, 7 not an image for this address.
A frame with a bad CRC gets no reply; the tool sends it again.
