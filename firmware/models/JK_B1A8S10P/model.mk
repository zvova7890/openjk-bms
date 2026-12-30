# JK_B1A8S10P: build options of this model (the Makefile includes this
# first; make READONLY=0 still overrides).
#
# Bring-up, a step at a time (docs/jk-b1a8s10p.md): all on, the balancer
# on V21.02's PA6 scale with no current fit yet (board.h).
# NOBALANCE=1: the balancer off; NOSWITCH=1: nothing switches (measuring
# only); READONLY=1: the EEPROM dump build
READONLY ?= 0
NOSWITCH ?= 0
NOBALANCE ?= 0

# The MCU (../../mcu/<name>/chip.h): the V21F board's. The V21H's, 20K RAM:
# make MCU=HK32F103CBT6A (untested on the board)
MCU ?= APM32F402CBT6
