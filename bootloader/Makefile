PROJECT = bootloader
BUILD_DIR = bin

CPPFILES = boot.cpp self_install.cpp

# STM32F103, the flash before the application (firmware/update.h, the
# MCU's chip.h)
LDSCRIPT = $(BUILD_DIR)/bootloader.ld
OPENCM3_LIB = opencm3_stm32f1
OPENCM3_DEFS = -DSTM32F1
ARCH_FLAGS = -mcpu=cortex-m3 -mthumb -msoft-float
OOCD_FILE = ../firmware/openocd.cfg

OPENCM3_DIR = ../libopencm3

# The board model, as the firmware's (make MODEL=<name>): its board.h
# Default: firmware/Makefile's, the two must match
MODEL ?= $(shell sed -n 's/^MODEL ?= *//p' ../firmware/Makefile)
MODEL_DIR = ../firmware/models/$(MODEL)
ifeq ($(wildcard $(MODEL_DIR)/board.h),)
$(error No $(MODEL_DIR)/board.h; models: $(notdir $(patsubst %/,%,$(dir $(wildcard ../firmware/models/*/board.h)))))
endif
INCLUDES += -I$(MODEL_DIR)
include $(MODEL_DIR)/model.mk
# The MCU: mcu/$(MCU)/chip.h, its flash and RAM (make MCU=<name>; default the
# model's, model.mk)
MCU_DIR = ../firmware/mcu/$(MCU)
ifeq ($(wildcard $(MCU_DIR)/chip.h),)
$(error No $(MCU_DIR)/chip.h; MCUs: $(notdir $(patsubst %/,%,$(dir $(wildcard ../firmware/mcu/*/chip.h)))))
endif
INCLUDES += -I$(MCU_DIR)

# The linker script, from bootloader.ld.in and update.h (the MCU's chip.h). Made
# here, before rules.mk: it insists the script exists. Rewritten only when
# it changes
LD_CPP = $(or $(PREFIX),arm-none-eabi-)gcc -E -P -undef -x c -I../firmware -I$(MODEL_DIR) -I$(MCU_DIR) -imacros update.h
$(shell mkdir -p $(BUILD_DIR); $(LD_CPP) bootloader.ld.in -o $(LDSCRIPT).new \
	&& (cmp -s $(LDSCRIPT).new $(LDSCRIPT) || mv $(LDSCRIPT).new $(LDSCRIPT)); rm -f $(LDSCRIPT).new)

# Remembers the model and MCU built last: others rebuild (and the old .d
# files go: they may name another MCU's chip.h)
MODEL_STAMP = $(BUILD_DIR)/model
STAMP_TEXT = $(MODEL) MCU=$(MCU)
$(shell mkdir -p $(BUILD_DIR); echo $(STAMP_TEXT) | cmp -s - $(MODEL_STAMP) || \
	{ find $(BUILD_DIR) -name '*.d' -delete; echo $(STAMP_TEXT) > $(MODEL_STAMP); })

include ../rules.mk

# Code in RAM (boot_self_install, .ramtext): expected
TGT_LDFLAGS += -Wl,--no-warn-rwx-segments

# boot_self_install runs while the bootloader's flash is erased: it must
# not branch out of itself (a call, or code the compiler moved out)
all: ramcheck
ramcheck: $(PROJECT).elf
	@arm-none-eabi-objdump -d -j .data $< | sed -n '/<boot_self_install>:/,/^$$/p' | awk ' \
		NR == 1 { start = strtonum("0x" $$1); next } \
		/^ *[0-9a-f]+:/ { last = strtonum("0x" substr($$1, 1, length($$1) - 1)); \
			if ($$0 ~ /\t(bl|blx|bx)[a-z.]*\t/ && $$0 !~ /\tbx\tlr/) { print "call: " $$0; bad = 1 } \
			if (match($$0, /\t(b|cb|cbn)[a-z.]*\t([a-z0-9]+, )?([0-9a-f]+) </, m)) { t = strtonum("0x" m[3]); \
				if (t < start || t > start + 0x400) { print "branch out: " $$0; bad = 1 } } } \
		END { if (!start) { print "no boot_self_install in RAM"; bad = 1 } \
			if (start < 0x20000000) { print "boot_self_install not in RAM"; bad = 1 } \
			if (bad) exit 1 }' \
		|| { echo "$<: boot_self_install must stay in RAM and call nothing"; exit 1; }

.PHONY: ramcheck

$(OBJS): $(MODEL_STAMP)

# Flash over Black Magic Probe: only the bootloader's pages
BMP_PORT ?= /dev/ttyACM0
BMP_FREQ ?= 100k
bmp: $(PROJECT).elf ramcheck
	@[ -c $(BMP_PORT) ] || { echo "No probe at $(BMP_PORT)"; exit 1; }
	arm-none-eabi-gdb -nx -batch -ex 'set confirm off' \
		-ex 'target extended-remote $(BMP_PORT)' -ex 'monitor frequency $(BMP_FREQ)' \
		-ex 'monitor swdp_scan' -ex 'attach 1' -ex 'load' \
		-ex 'kill' $(PROJECT).elf 2>&1 | grep -v -i python | tee bin/bmp.log
	@! grep -qE "could not|not supported|Error" bin/bmp.log || { echo "Flashing failed"; exit 1; }

.PHONY: bmp
