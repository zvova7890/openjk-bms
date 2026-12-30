PROJECT = buzzer-probe
BUILD_DIR = bin

CPPFILES = probe.cpp

LDSCRIPT = ../../firmware/jk-bms.ld
OPENCM3_LIB = opencm3_stm32f1
OPENCM3_DEFS = -DSTM32F1
ARCH_FLAGS = -mcpu=cortex-m3 -mthumb -msoft-float

OPENCM3_DIR = ../../libopencm3

include ../../rules.mk
