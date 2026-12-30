# Host tests: the firmware's logic built for the PC, against fakes of the
# hardware and a simulated FreeRTOS (sim.h).
#
#     make            build and run them all (from firmware/: make test)
#     make run T=ocp  only the tests whose name has "ocp"
#     TEST_VERBOSE=1  the firmware's log as it runs

MODEL ?= JK_BD4A8S4P
include ../models/$(MODEL)/model.mk
BUILD = build
SRC = ..
CXX ?= g++
CXXFLAGS = -std=gnu++20 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-volatile \
	-pthread -DNOSWITCH=0 -DNOBALANCE=0 -Ifake/include -I$(SRC)/models/$(MODEL) -I$(SRC)/mcu/$(MCU) -I$(SRC) -I. -MMD -MP
LDFLAGS = -pthread

COMMON = $(BUILD)/sim.o $(BUILD)/fakes.o $(BUILD)/testlib.o

TESTS = $(BUILD)/test_protect $(BUILD)/test_app_flags $(BUILD)/test_jk_write $(BUILD)/test_balance_pick \
	$(BUILD)/test_settings $(BUILD)/test_soc $(BUILD)/test_jk_protocol $(BUILD)/test_modbus

all: run

run: $(TESTS)
	@for t in $(TESTS); do echo "== $$(basename $$t)"; $$t $(T) || exit 1; done

$(BUILD)/%.o: %.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/fw_%.o: $(SRC)/%.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/board.o: $(SRC)/models/$(MODEL)/board.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/test_protect: $(BUILD)/test_protect.o $(BUILD)/fw_jk_write.o $(BUILD)/fw_precharge.o $(BUILD)/fw_button.o $(BUILD)/board.o $(BUILD)/fw_syslog.o $(COMMON)
	$(CXX) $(LDFLAGS) $^ -o $@

$(BUILD)/test_app_flags: $(BUILD)/test_app_flags.o $(COMMON)
	$(CXX) $(LDFLAGS) $^ -o $@

$(BUILD)/test_jk_write: $(BUILD)/test_jk_write.o $(BUILD)/fw_jk_write.o $(BUILD)/fw_syslog.o $(COMMON)
	$(CXX) $(LDFLAGS) $^ -o $@

$(BUILD)/test_balance_pick: $(BUILD)/test_balance_pick.o $(BUILD)/fw_balance_pick.o $(COMMON)
	$(CXX) $(LDFLAGS) $^ -o $@

$(BUILD)/test_settings: $(BUILD)/test_settings.o $(COMMON)
	$(CXX) $(LDFLAGS) $^ -o $@

$(BUILD)/test_soc: $(BUILD)/test_soc.o $(BUILD)/fw_soc.o $(COMMON)
	$(CXX) $(LDFLAGS) $^ -o $@

$(BUILD)/test_jk_protocol: $(BUILD)/test_jk_protocol.o $(BUILD)/fw_jk_protocol.o $(COMMON)
	$(CXX) $(LDFLAGS) $^ -o $@

$(BUILD)/test_modbus: $(BUILD)/test_modbus.o $(BUILD)/fw_modbus.o $(COMMON)
	$(CXX) $(LDFLAGS) $^ -o $@

# The settings table in docs/settings.md (from firmware/: make docs)
$(BUILD)/docs: $(BUILD)/docs.o
	$(CXX) $(LDFLAGS) $^ -o $@

docs: $(BUILD)/docs
	$(BUILD)/docs ../../docs/settings.md

clean:
	rm -rf $(BUILD)

.PHONY: all run clean docs
-include $(wildcard $(BUILD)/*.d)
