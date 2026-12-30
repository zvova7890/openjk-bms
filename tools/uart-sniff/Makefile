PROJECT = uart-sniff
BUILD_DIR = bin

CPPFILES = sniff.cpp

# The sample loop must be fast (comes after the -Os in rules.mk)
CXXFLAGS += -O2

LDSCRIPT = ../../firmware/jk-bms.ld
OPENCM3_LIB = opencm3_stm32f1
OPENCM3_DEFS = -DSTM32F1
ARCH_FLAGS = -mcpu=cortex-m3 -mthumb -msoft-float

OPENCM3_DIR = ../../libopencm3

include ../../rules.mk
