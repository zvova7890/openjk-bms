# JK-B1A8S10P (100 A, HW V21F)

Model `JK_B1A8S10P` (`firmware/models/JK_B1A8S10P/`). Stock software V21.02,
MCU Geehy APM32F402CBT6, Bluetooth chip HCG32P03 / HCG32P0B. The addresses
below are in the stock V21.02 firmware.

## Read-only build

`READONLY=1` (off by default; any model has it), for saving the EEPROM
before the normal firmware writes to it:

- no EEPROM writes: `eeprom_write()` refuses and logs; `eeprom set` / `write`
  answer "read-only build"; the app's write commands get ACK_FAILED
- only the power hold, Bluetooth, the console and the buzzer run: no ADC,
  MOSFETs, balancer, cell measuring, aux chip, protection or button. Their
  pins stay inputs, as reset leaves them; the 595 holds only bits 0 and 4
- console: help, log, quiet, uptime, heap, tasks, beep, reboot, update,
  poweroff, eeprom (dump, get), watch; with HWSCAN=1 also i2cscan and pin
- the app connects and gets frames 01 / 03 from the EEPROM, frame 02 with
  zeros

```
make -C firmware MODEL=JK_B1A8S10P READONLY=1 full     # bootloader + application
tools/eeprom-save.py eeprom-b1a8s10p.bin    # the 2 KB EEPROM over Bluetooth
```

## Same as JK_BD4A8S4P

| What | Where in the stock firmware |
|---|---|
| 16 MHz crystal, HSE / 2 × 9 = 72 MHz, flash latency 2, APB1 / 2 | SystemInit 0x08017298 |
| Three 74HC595: SER PB12, RCLK PB13, SRCLK PB14, OE PB15 (active low), 24 bits, highest first | 0x0800d4fc, 0x080098b8, 0x08009908 |
| 595 bit 0 power hold, bit 4 Bluetooth power | 0x0800a40c, the BLE task |
| Bluetooth: USART2 PA2 / PA3, 115200 8N1, TX by DMA1 channel 7 | 0x08004512, 0x080045c2 |
| Buzzer PA15, TIM2_CH1 partial remap | 0x080076c2, 0x08007726 |
| EEPROM 24C16, bit-banged I2C PB6 SCL / PB7 SDA, address 0xA0, 16-byte pages | 0x08008426 read, 0x080084c6 write |

Different from it, all in `firmware/models/JK_B1A8S10P/board.h`: the cell
divider (2.5), the voltage reference (2.35..2.55 V), the balancer current's
scale, the current sensor's scale with the factory's calibration, and where
the system log of this firmware is.

## Bluetooth

Same JK protocol (the device info frame has the same layout), same link.
The module is different. The stock BLE task (0x08004144) does what
JK_BD4A8S4P's doesn't:

- powers the module (595 bit 4), waits 1.5 s, sends `AT\r\n` and wants `OK`
  within 150 ms, twice (0x08002808); no answer: ten beeps
- names it: `AT+NAME<Bluetooth name>\r\n` (0x0800287c)
- when nothing came in for 200 ms, sends `AT\r\n` again: an `OK` means no
  phone is connected (the module answers commands only then). Long silence:
  the module powered off and on, then named again
- sends a frame in 150-byte pieces, 10 ms after each and 50 ms after the
  frame (0x080028a8)

This firmware names the module as the original does (`ble.cpp`, on every board):
`AT`, and on an `OK` within 150 ms (no phone connected) `AT+NAME<name>`,
the device name from the device info (the app's rename), at boot, when the
module powers on and after a rename; while a phone is connected, again
every 30 s. A phone can show the old name for a while, from its cache. It
sends in the same pieces with the same gaps: the module loses data sent in
a burst.

## EEPROM

The same layout as JK_BD4A8S4P's up to 0x24E: settings (marker 0x000, words
at 1 + 4n), device info (marker 0x125, block 0x126..0x249), voltage
calibration (marker 0x24A, float at 0x24B). Then:

| Address | V21.02 |
|---|---|
| 0x24F / 0x250..0x25B | marker, current calibration: 12 bytes, checksum first, factors around 10000 |
| 0x25C / 0x25D..0x35C | marker, 256 bytes of 5-byte records (most likely the system log) |
| 0x35D, 0x362, 0x367, 0x36C, 0x371 | marker + u32 each (capacity and counters) |
| 0x377..0x7FF | not used |

The system log of this firmware is at 0x500 here, not at 0x256 as on the 40 A board: that
would overwrite the current calibration.

## SWD pads

Five plated holes at the board's edge, between the buzzer and the
transformer (board V21.0). From the buzzer's side:

| Pad | |
|---|---|
| `rst` | MCU reset (NRST). Needed with the stock firmware: it switches the SWD pins off, the probe has to connect under reset ([README.md](../README.md#the-original-mcu-full-erase-first)) |
| `gnd` | Ground |
| `io` | SWDIO |
| `clk` | SWCLK |
| `3.3v` (a gap apart) | The board's 3.3 V: the probe's voltage reference (VTref) |

![The SWD pads](img/jk-b1a8s10p-swd.jpg)

Where they are on the board (top edge, the red labels):

![The whole board](img/jk-b1a8s10p-board.jpg)

Don't feed 3.3 V in from the probe while the board has its own supply. The
row of five holes behind the buzzer is another header, not SWD.
