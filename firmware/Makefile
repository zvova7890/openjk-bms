PROJECT = jk-bms
BUILD_DIR = bin

FREERTOS_CFILES = Source/tasks.c \
	Source/list.c \
	Source/timers.c \
	Source/queue.c \
	Source/stream_buffer.c \
	Source/portable/GCC/ARM_CM3/port.c \
	Source/portable/MemMang/heap_4.c

CPPFILES = main.cpp \
	buzzer.cpp \
	ble.cpp \
	ble_uart.cpp \
	jk_frames.cpp \
	modbus.cpp \
	rs485.cpp \
	jk_protocol.cpp \
	jk_write.cpp \
	log.cpp \
	watchdog.cpp \
	console.cpp \
	format.cpp \
	shiftreg.cpp \
	adc.cpp \
	button.cpp \
	aux.cpp \
	cells.cpp \
	eeprom.cpp \
	mosfet.cpp \
	balance.cpp \
	balance_pick.cpp \
	calib.cpp \
	status.cpp \
	protect.cpp \
	resetinfo.cpp \
	update.cpp soc.cpp precharge.cpp sleep.cpp syslog.cpp

CFILES = $(FREERTOS_CFILES) \
	printf/printf.c

# STM32F103: the memory sizes are the MCU's (mcu/<mcu>/chip.h)
LDSCRIPT = $(BUILD_DIR)/jk-bms.ld
OPENCM3_LIB = opencm3_stm32f1
OPENCM3_DEFS = -DSTM32F1
ARCH_FLAGS = -mcpu=cortex-m3 -mthumb -msoft-float
OOCD_FILE = openocd.cfg

SHARED_DIR = ../FreeRTOS
VPATH += $(SHARED_DIR)
INCLUDES += -I../FreeRTOS/Source/portable/GCC/ARM_CM3
OPENCM3_DIR = ../libopencm3
FREERTOS_DIR = ../FreeRTOS/Source

# The board model: models/$(MODEL)/ (make MODEL=<name>): model.h, its
# settings and device info (settings.h), board.h its pins, board.cpp what
# it does its own way
# JK_BD4A8S4P - 40A
# JK_B1A8S10P - 100A
MODEL ?= JK_B1A8S10P
MODEL_DIR = models/$(MODEL)
ifeq ($(wildcard $(MODEL_DIR)/model.h),)
$(error No $(MODEL_DIR)/model.h; models: $(notdir $(patsubst %/,%,$(dir $(wildcard models/*/model.h)))))
endif
INCLUDES += -I$(MODEL_DIR)
# The model's own build options (MCU, READONLY, ...)
include $(MODEL_DIR)/model.mk
# The MCU: mcu/$(MCU)/chip.h, its flash and RAM (make MCU=<name>; default the
# model's, model.mk)
MCU_DIR = mcu/$(MCU)
ifeq ($(wildcard $(MCU_DIR)/chip.h),)
$(error No $(MCU_DIR)/chip.h; MCUs: $(notdir $(patsubst %/,%,$(dir $(wildcard mcu/*/chip.h)))))
endif
INCLUDES += -I$(MCU_DIR)

# The linker script, from jk-bms.ld.in and update.h (the MCU's chip.h). Made
# here, before rules.mk: it insists the script exists. Rewritten only when
# it changes
LD_CPP = $(or $(PREFIX),arm-none-eabi-)gcc -E -P -undef -x c -I. -I$(MODEL_DIR) -I$(MCU_DIR) -imacros update.h
$(shell mkdir -p $(BUILD_DIR); $(LD_CPP) jk-bms.ld.in -o $(LDSCRIPT).new \
	&& (cmp -s $(LDSCRIPT).new $(LDSCRIPT) || mv $(LDSCRIPT).new $(LDSCRIPT)); rm -f $(LDSCRIPT).new)
CPPFILES += $(MODEL_DIR)/board.cpp
# CPU sleep when idle (sleep.h): off while developing, SLEEP=1 for the
# board in use
SLEEP ?= 1
DEFINES += -DCPU_SLEEP=$(SLEEP)
# Hardware-finding console commands (scan, i2cscan, pin): HWSCAN=1 builds
# them in, ~3.5 KB of flash; off for the board in use
HWSCAN ?= 0
DEFINES += -DHWSCAN=$(HWSCAN)
# Read-only build, for a board whose hardware isn't known yet: no EEPROM
# writes, only the power hold, Bluetooth, the console and the buzzer run,
# the console offers only what touches nothing else (READONLY=1)
READONLY ?= 0
DEFINES += -DREADONLY=$(READONLY)
# Measuring build, for a board whose switching isn't checked yet: all as
# usual (EEPROM, cells, current, protection, the app), but the MOSFETs,
# precharge and heater never switch on and the balancer doesn't run
# (NOSWITCH=1)
NOSWITCH ?= 0
DEFINES += -DNOSWITCH=$(NOSWITCH)
# The balancer alone off (no balancing, no wire resistance scan), the
# MOSFETs as usual (NOBALANCE=1)
NOBALANCE ?= 0
DEFINES += -DNOBALANCE=$(NOBALANCE)
ifeq ($(HWSCAN),1)
CPPFILES += scan.cpp i2cscan.cpp
endif
# designated initializers (model.h)
CXXSTD = -std=gnu++20 -Wno-volatile -Wno-register

# Remembers the model, MCU and options built last: others rebuild
# everything (and the old .d files go: they may name another MCU's chip.h)
MODEL_STAMP = $(BUILD_DIR)/model
STAMP_TEXT = $(MODEL) MCU=$(MCU) SLEEP=$(SLEEP) HWSCAN=$(HWSCAN) READONLY=$(READONLY) NOSWITCH=$(NOSWITCH) NOBALANCE=$(NOBALANCE)
$(shell mkdir -p $(BUILD_DIR); echo $(STAMP_TEXT) | cmp -s - $(MODEL_STAMP) || \
	{ find $(BUILD_DIR) -name '*.d' -delete; echo $(STAMP_TEXT) > $(MODEL_STAMP); })

include ../rules.mk
# Nothing prints %f: without it printf takes less stack and flash
DEFINES := $(filter-out -DHAS_FLOAT,$(DEFINES))

$(OBJS): $(MODEL_STAMP)

# The settings table in docs/settings.md, from the model's model.h
docs:
	$(MAKE) -C test MODEL=$(MODEL) MCU=$(MCU) docs

.PHONY: docs


# Host tests (test/): the logic on the PC, against fakes of the hardware
test:
	$(MAKE) -C test MODEL=$(MODEL) MCU=$(MCU) run

.PHONY: test

# The whole flash from its start in one file: the bootloader (made first),
# 0xff up to the application, the application. For QEMU (docs/qemu.md) or a
# programmer: write at 0x08000000
BOOT_SIZE := $(shell echo BOOT_SIZE | $(LD_CPP) - | tail -1)
full: $(PROJECT)-full.bin

$(PROJECT)-full.bin: $(PROJECT).bin FORCE
	$(MAKE) -C ../bootloader MODEL=$(MODEL) MCU=$(MCU)
	@size=$$(stat -c %s ../bootloader/bootloader.bin); \
	[ $$size -le $$(($(BOOT_SIZE))) ] || { echo "bootloader $$size bytes, over $(BOOT_SIZE)"; exit 1; }
	$(OBJCOPY) -I binary -O binary --pad-to=$$(($(BOOT_SIZE))) --gap-fill=0xff \
		../bootloader/bootloader.bin $@.boot
	cat $@.boot $(PROJECT).bin > $@
	rm -f $@.boot
	@echo "$@: bootloader at 0x08000000, application at +$(BOOT_SIZE)"

FORCE:
.PHONY: full FORCE

# Flash over Black Magic Probe. BMP_RST=1: connect under reset (a SLEEP=1
# build may not attach while the core sleeps)
BMP_PORT ?= /dev/ttyACM0
BMP_FREQ ?= 100k
BMP_RST ?= 0
bmp: $(PROJECT).elf
	@[ -c $(BMP_PORT) ] || { echo "No probe at $(BMP_PORT)"; exit 1; }
	arm-none-eabi-gdb -nx -batch -ex 'set confirm off' \
		-ex 'target extended-remote $(BMP_PORT)' -ex 'monitor frequency $(BMP_FREQ)' \
		$(if $(filter 1,$(BMP_RST)),-ex 'monitor connect_rst enable') \
		-ex 'monitor swdp_scan' -ex 'attach 1' -ex 'load' -ex 'compare-sections' \
		-ex 'kill' $(PROJECT).elf 2>&1 | grep -v -i python | tee bin/bmp.log
	@! grep -qE "MIS-MATCHED|could not|not supported|Error" bin/bmp.log || { echo "Flashing failed"; exit 1; }

.PHONY: bmp
