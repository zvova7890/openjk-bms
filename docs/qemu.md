# The firmware in QEMU

Machines for QEMU 11.1.4, not in upstream. `-M stm32f103`, the
bare chip, and `-M jk-bd4a8s4p`, the chip with the JK_BD4A8S4P board around
it (the default in the tools; ["The board"](#the-board) below). They run the bootloader
and the application unchanged: FreeRTOS, interrupts, DMA, the console over
USART2. `tests/qemu` drives the board from pytest (["Tests"](#tests)).

## Build

The QEMU source with these machines isn't in this repository: it will be
published later as its own, with a branch for the tests. With it in `qemu/`:

    cd qemu/src/qemu-11.1.4
    mkdir build-f103 && cd build-f103
    ../configure --target-list=arm-softmmu --disable-docs --disable-tools \
        --disable-guest-agent --disable-user --without-default-features --enable-tcg
    ninja qemu-system-arm

`tools/qemu-board.py` finds it there (or `--qemu`, `QEMU=`).

## Run

    tools/qemu-board.py                                   # prints the console pty
    tools/ble-console/ble-console.py -s /dev/pts/N        # the console on it

    tools/qemu-board.py --send "status@3"                 # scripted
    tools/qemu-board.py --eeprom ee.bin                   # the EEPROM from / to a file (copy a backup)
    tools/qemu-board.py --cells 3300,3310,3290,3305       # cell mV (one value: all 8)
    tools/qemu-board.py --set load-ma=-3000 --set temp4=650   # any board property
    tools/qemu-board.py --aux /tmp/aux.sock               # aux bytes from a socket (PB2) instead
    tools/qemu-board.py --machine jk-b1a8s10p             # the 100 A board (JK_B1A8S10P, V21: 32 KB of RAM, Cortex-M4, UART4/5, its analog scales; VDDA 2482)
    tools/qemu-board.py --machine jk-b1a8s10p-20k         # the same with 20 KB of RAM, a Cortex-M3 (the V21H board): MCU=HK32F103CBT6A builds
    tools/qemu-board.py --machine stm32f103               # the bare chip
    tools/qemu-board.py --gdb 3333                        # gdb stub
    tools/qemu-board.py -S                                # stopped at reset until gdb continues (:3333)
    tools/qemu-board.py -u 1,2,3                          # ptys on USART1..3 (default: 2 only)
    make -C firmware full                                 # one image: firmware/jk-bms-full.bin
    tools/qemu-board.py --image firmware/jk-bms-full.bin  # (the bootloader padded to 8 KB, the app)

The 100 A board's builds need its machine (`jk-b1a8s10p`): on the default,
the 40 A board with 20 KB of RAM, their stack is past the end of RAM.
`tools/jkqemu.py` picks the machine from the image by itself,
`qemu-board.py` doesn't.

`--buzzer` plays the board's buzzer on this computer (PipeWire's `pw-cat`):
the start-up chime, `beep`. The board model stamps
each tone with the virtual time, so the tones keep their lengths;
`--buzzer-raw FILE` writes the samples to a file instead (s16, mono, 48 kHz).

It boots through its bootloader and sends `AT` to the Bluetooth module on
USART2. Unanswered twice, it gives up on the module and never answers the
app; `--ble` (the bridge) and `tools/jkqemu.py` answer `OK` as the module
does.

In gdb (`--gdb` / `-S`) FreeRTOS tasks are threads: `info threads` (name,
state, priority, stack never used), `thread N`, `bt`, `thread apply all bt`.
`tools/freertos-gdb-proxy.py` sits in front of QEMU's stub: it reads the
task lists from memory and answers gdb's thread questions, a task's
registers from what the port saved on its stack (read-only; stepping runs
the CPU, so the task running). It works in front of the Black Magic Probe
too:

    tools/freertos-gdb-proxy.py --elf firmware/jk-bms.elf --upstream /dev/ttyACM0 --port 3333
    arm-none-eabi-gdb firmware/jk-bms.elf -ex 'target extended-remote :3333' \
        -ex 'monitor swdp_scan' -ex 'attach 1'

The real JK app: `--ble [NAME]` makes the PC the Bluetooth module
(`tools/ble-bridge.py`, a BLE peripheral through BlueZ; the adapter needs
the peripheral role). It copies the BK3432: service FFE0 (FFE1 write /
notify, FFE2), its Device Information, its advertisement (the name, FFE0 and
FEE7, manufacturer data 0x0b65 `88 a0` + a MAC: the adapter's, or `--mac`
on the bridge). Toward the MCU: `OK` to `AT` while no phone is connected,
`AT+NAME` renames it; with a phone subscribed `AT` lines get no answer and
aren't passed on (stock sends one every 100 ms, connected or not: no `OK` is
how it knows a phone is there), the rest is transparent, data in
notifications of the MTU's size. Its log: `tmp/ble-bridge.log` (data, AT,
reads, the phone's connect and pairing events). The app sees a new device (another
address). The PC's own `ble-console` can't reach it (same adapter): use the
phone, or `ble-console -s` without `--ble`.

    tools/qemu-board.py --ble JK-QEMU --no-icount

This firmware with the phone: add `--no-icount`. With icount, its idle WFI
stretches short task delays (the 10 ms between a frame's pieces, the 50 ms
frame gap) to 0.4..1.7 s, and the app (the new iPhone one) gives up on
answers that slow: 0x96's frames and acknowledgement come 1.2..1.7 s after
the request instead of 0.1..0.3 s.

Time: `qemu-board.py` runs QEMU with `-icount shift=auto` (virtual time
from executed instructions, kept near real time). Without it virtual time
is the host clock and an interrupt can come later than the next UART byte
(87 µs at 115200): stock firmware, which takes USART2 byte by byte in its
interrupt, lost every other byte and never saw the app's 20-byte commands;
the aux soft UART lost frames. `--no-icount` for the old way.

Lines starting with `!` in `--send` go to the QEMU monitor. Letting go of a
pin, as the Bluetooth module powered off (PA3: its TX): `!qom-set
/machine/soc/gpio[0] ext-driven 0`; driving it again: `... ext-driven 8`.

## The model

| Part | Modelled | Not |
|---|---|---|
| Core | Cortex-M3, NVIC, SysTick, 72 MHz fixed; DWT cycle counter; DEMCR | cycle timing (TCG: no real instruction times) |
| Memory | flash 128 KB (`-global stm32f103-soc.flash-size=65536`), SRAM 20 or 32 KB; erasing and programming, kept in a file | |
| System memory | F_SIZE, the unique ID (`--uid`, `-global stm32f103-soc.uid=`), option bytes (no protection); the rest of 0x1ffff000.. reads 0xff | the ST bootloader |
| RCC | oscillators and PLL ready at once, SWS = SW, reset flags; the CPU clock follows SW (HSI 8 MHz from reset, HSE 16 MHz, PLL 72 MHz) | the clock tree (the PLL settings) |
| GPIO A..E | modes, IDR from mode (push-pull, open-drain, pull-up / -down), BSRR / BRR; outside levels per pin (`ext-driven`, `ext-level`) | the lock |
| EXTI, AFIO | edges on the selected port's pins, PR, IMR, SWIER, 7 interrupts | events |
| TIM1..TIM4 | up-counting, PSC / ARR buffering (ARPE), update and compare flags and interrupts, one-pulse; a channel's PWM duty for a board model (`stm32f1_timer_pwm_duty`: mode 1 / 2, CCxE, MOE) | other counting modes, output pins, capture, slave modes, DMA |
| USART1..3 | receive paced at the baud rate (a burst taken from the chardev at once, into DR a frame apart), ORE, IDLE, the SR-then-DR clear (DMA reads count), a break when the RX pin is low, DMA requests, EIE | parity, noise, LIN, flow control, transmit timing |
| DMA1 | 7 channels, peripheral requests, sizes, increments, circular, HT / TC / TE | priorities, transfer time |
| ADC1 / 2 | software-started regular conversions, scan and continuous (a conversion time apart: SMPR at a 12 MHz ADC clock), ADC1's DMA request (DMA1 channel 1), halfword reads; the board model's value at each conversion, else a fixed value per channel (`-global stm32f1-adc.chN=`) | injected channels, external triggers, the analog watchdog, dual mode |
| BKP, PWR | read back | |
| IWDG | KR, PR, RLR on the LSI (`stm32f103-soc.lsi-hz`, 40 kHz; settable with `qom-set /machine/soc lsi-hz`); at 0 a system reset with RCC_CSR.IWDGRSTF | the window, SR's update flags (always 0) |
| I2C, RTC, USB, CAN, CRC | | unimplemented: reads 0 (`-d unimp` logs them) |

`stm32f1-pin-uart`: bytes from a chardev bit-banged onto a pin (8N1), for
software UARTs: `-device stm32f1-pin-uart,chardev=ID,port=1,pin=2,baud=2400`.

On the bare chip nothing of the JK board is there: no EEPROM on PB6 / PB7,
no cells (the ADC reads 0), the comparator inputs read low (tripped).

## The board

`-M jk-bd4a8s4p` (`hw/arm/jk_bd4a8s4p.c`), from [docs/hardware.md](hardware.md):

| Part | Modelled | Not |
|---|---|---|
| 74HC595 x 3 (PB12..15) | shift, latch, OE, the 24 outputs (`74hc595`, reusable; `/machine/board/sr` property `outputs`) | timing |
| EEPROM (PB6 / 7) | a 24C32 as 16 blocks of 256 at 0x50.., page writes (16), random and sequential reads, from / to a file (`gpio-i2c-eeprom`, saved at each STOP; `--eeprom`, `-global gpio-i2c-eeprom.file=`) | write time (no busy NACK), clock stretching |
| Cells (PA4, PA5, PA11) | the cell the taps and polarity select, PA5 = cell / 1.68 in measure mode, PA4 = (cell + 30000 mV) / 21 in precheck (the precheck mode), 0 with the measurement off; noise (`noise-mv`); the drop through the cell's path while the balancer works on it (`wire-mohm0..7`, default 150) | settling |
| Balancer (PA6..8, bit 8) | draw (TIM3_CH2 duty) and push (TIM1_CH1) on the selected cell, PA6 = 2020 mV ± the current, the capacitor's voltage (draws fill it, pushes empty it, no push under 0.92 V), the charge moved per cell (`bal-uas0..7`, µA s) | the converter's dynamics: the current follows the duty at once |
| Aux chip (PB2) | a frame a second, 2400 8N1: the pack current as counts (aux.h's scale), T1..T4 and MOS as NTC ohms (`temp0..4`, 0.1 °C, -1000 = not fitted); `aux=false` stops it | bytes 6, 28 |
| Pack | a load or charger (`load-ma`, + charging) that flows only through its MOSFET (PA12 high = charge, PB5 low = discharge; `flow-ma`); cells move with the charge (`mv-per-ah`, 0: fixed), the balancer's too | the body diodes, the precharge resistor |
| Comparators | PB0 short circuit (`short-ok`), PB3 charge over-current (`charge-ok`): low = tripped | |
| Button (PA1) | pressed (`button`): the supply through its divider (pack * 0.094) | |
| Power | the power hold (595 bit 0) let go after it was on ends QEMU, as the board switches off (`power-off-exits`) | |
| Buzzer (PA15) | its tone in the log when it changes (`buzzer`, off by default): TIM2_CH1's PWM (this firmware) or PA15 toggled as a GPIO; `qemu-board.py --buzzer` plays it here through `pw-cat` | the buzzer's own sound: a square wave |
| Bluetooth power (bit 4) | PA3 driven high while on, let go while off | the module |
| Analog supply | `vdda-mv` (3000): the ADC's reference. Set it to the EEPROM's vref calibration for right readings | |

The properties are on `/machine/board`, settable while it runs (`qom-set`
in the monitor, QMP, `--set`); `vclock-ms` reads QEMU's virtual clock.
Pin levels: `/machine/soc/gpio[N]` property `levels` (IDR).

## Tests

`tools/jkqemu.py` runs the board under Python: board properties over QMP,
the console and the app protocol on USART2 (JK frames split from the text,
frame 02 decoded), waits in virtual seconds. It plays the Bluetooth module
as the bridge does (`OK` to `AT` until the first app request). The EEPROM
file is a copy. `Board(rs485=True)` puts USART1 on a pty too:
`rs485_exchange()` sends bytes there and returns the answer
(`tests/qemu/test_rs485.py`: the Modbus images, errors, writes, the XMODEM
update).

    pytest tests/qemu                 # ~2 min: virtual time runs at about real time
    pytest tests/qemu -k short

`tests/qemu/test_board.py`: cells
read within 2 mV, a cell's change, the wire scan (a 400 mΩ cell among 150),
EEPROM writes kept over a restart, aux current and temperatures, a load
flowing once discharge is on, no aux frame blocking both, the short-circuit
comparator (off at once, back after the 5 s recovery), cell OVP and UVP
(the other direction stays on), cells charging, the balancer drawing from
the highest cell, and `poweroff` ending the run. The EEPROM image they
start from isn't in the repository (`tests/qemu/conftest.py` has the path).

When the firmware lets go of the power hold, QEMU ends and `qemu-board.py`
says so (`qemu ended: 0 (... switched itself off ...)`); `--set
power-off-exits=false` keeps it running.
