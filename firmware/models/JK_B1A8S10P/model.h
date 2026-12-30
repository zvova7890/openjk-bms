#pragma once
/*
 * JK_B1A8S10P: its settings block, device info and what the app offers.
 * For now JK_BD4A8S4P's: the stock V21.02 keeps its settings, device info
 * and calibration at the same EEPROM addresses (docs/jk-b1a8s10p.md), the
 * ranges and the app's extra fields not checked.
 * Included by settings.h only (which checks it at compile time); the
 * fields are described there (setting::Def). make docs puts the table in
 * docs/settings.md.
 */

/* Device info (frame 03) when the EEPROM has no device info block
 * (marker at 0x2e5); with one, the whole block comes from there. The
 * model: the app picks its protocol table by this name */

#define BMS_MODEL     "JK-B1A8S10P"	// as the stock V21.02 reports it
#define BMS_HARDWARE  "21F"		// F: the APM32F402. The V21H's HK32F103 build says it too, when the EEPROM has no block
#define BMS_SOFTWARE  "21.02"
/* The firmware-info header's type id (main.cpp): 67, as a stock
 * V21.00 B1A8S10P reports it */
#define BMS_TYPE_ID   67

/* Device info frame bytes 150..297 and 298 ("Protocol Version" in the
 * app's table) as the stock V21.02 sends them (frame 03 read from this
 * board). The 40 A board's 15.41 values with protocol version 0 make the
 * app call a 21F board "not supported" (jk_protocol.cpp) */
#define BMS_DEVICE_INFO_TAIL { \
	0xff, 0xfb, 0xff, 0xff, 0x1f, 0xa9, 0x1e, 0x0e, 0x00, 0x00, 0x00, 0x00, \
	0x90, 0x1f, 0x00, 0x00, 0x00, 0x00, 0xc0, 0xd8, 0xa7, 0x32, 0xa4, 0x00, \
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, \
	0xff, 0xe7, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, \
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, \
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, \
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, \
	0x09, 0x08, 0x00, 0x01, 0x64, 0x00, 0x00, 0x00, 0x5f, 0x00, 0x00, 0x00, \
	0x3c, 0x00, 0x00, 0x00, 0x32, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, \
	0x00, 0x00, 0x00, 0x00, 0x10, 0x0e, 0x00, 0x00, 0x05, 0x32, 0x00, 0x1e, \
	0x0f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00, \
	0x00, 0x00, 0x00, 0x00, 0x00, 0xfe, 0xbf, 0x20, 0x86, 0x08, 0x00, 0x00, \
	0x00, 0x00, 0x00, 0x00, \
}
#define BMS_PROTOCOL_VERSION 2
/* Per board, not per model: every board without its own EEPROM block
 * reports these */
#define BMS_NAME           "JK-B1A8S10P"	// the Bluetooth name too (AT+NAME)
#define BMS_PASSCODE       "1234"	// the device passcode
#define BMS_DATE           "000000"	// manufacturing date
#define BMS_SERIAL         "000000000000"	// 12 (the frame then has "000", as the original)
#define BMS_USER_DATA      "JK-BMS"
#define BMS_SETUP_PASSCODE "123456"
#define BMS_USER_DATA2     "JK-BMS"

namespace setting
{

enum Id
{
	SLEEP_MV = 0,
	CELL_UVP,
	CELL_UVPR,
	CELL_OVP,
	CELL_OVPR,
	BAL_TRIGGER,
	SOC100_MV,
	SOC0_MV,
	RCV_MV,
	RFV_MV,
	POWEROFF_MV = 10,
	CHG_MA,
	CHG_OC_S,
	CHG_OC_REC_S,
	DSG_MA,
	DSG_OC_S,
	DSG_OC_REC_S,
	SCP_REC_S,
	BAL_MA,
	CHG_OT,
	CHG_OTR = 20,
	DSG_OT,
	DSG_OTR,
	CHG_UT,
	CHG_UTR,
	MOS_OT,
	MOS_OTR,
	CELL_COUNT,
	CHG_ON,
	DSG_ON,
	BAL_ON = 30,
	CAPACITY_MAH,
	SCP_DELAY_US,
	BAL_START_MV,
	WIRE_UOHM,		// 34..65
	ADDRESS = 66,
	PRECHARGE_S,
};

constexpr Def TABLE[] = {
	{ .n = SLEEP_MV, .name = "Smart sleep voltage", .unit = "mV",
	  .doc = "with the app's Smart Sleep switch, bit 6 of the switch word: the lowest cell at or under it, "
		"current under 160 mA, for the smart sleep time, and the board switches off",
	  .min = 1200, .max = 4400, .def = 4150, .board = "4150" },
	{ .n = CELL_UVP, .name = "Cell UVP", .unit = "mV", .min = 1200, .max = 4400, .def = 2800,
	  .under = SOC0_MV, .over = POWEROFF_MV, .board = "2820" },
	{ .n = CELL_UVPR, .name = "Cell UVP recovery", .unit = "mV", .min = 1200, .max = 4400, .def = 2900,
	  .under = CELL_OVPR, .over = SOC0_MV, .board = "2850" },
	{ .n = CELL_OVP, .name = "Cell OVP", .unit = "mV", .min = 1200, .max = 4400, .def = 4200,
	  .over = RCV_MV, .board = "4200" },
	{ .n = CELL_OVPR, .name = "Cell OVP recovery", .unit = "mV", .min = 1200, .max = 4400, .def = 4150,
	  .under = SOC100_MV, .over = CELL_UVPR, .board = "4170" },
	{ .n = BAL_TRIGGER, .name = "Balance trigger", .unit = "mV", .doc = "highest - lowest",
	  .min = 3, .max = 1000, .def = 10, .board = "10" },
	{ .n = SOC100_MV, .name = "SOC 100 % voltage", .unit = "mV", .min = 1200, .max = 4400, .def = 4150,
	  .under = RCV_MV, .over = CELL_OVPR, .board = "4180" },
	{ .n = SOC0_MV, .name = "SOC 0 % voltage", .unit = "mV", .min = 1200, .max = 4400, .def = 3000,
	  .under = CELL_UVPR, .over = CELL_UVP, .board = "2840" },
	{ .n = RCV_MV, .name = "Request charge voltage (RCV)", .unit = "mV", .min = 1200, .max = 4400,
	  .def = 4190, .under = CELL_OVP, .over = SOC100_MV, .board = "4190" },
	{ .n = RFV_MV, .name = "Request float voltage (RFV)", .unit = "mV", .min = 1200, .max = 4400,
	  .def = 4100, .board = "4100" },
	{ .n = POWEROFF_MV, .name = "Power off voltage", .unit = "mV",
	  .doc = "lowest cell at or under it for 60 s, pack current within ±1 A: the board switches off",
	  .min = 1200, .max = 4400, .def = 2800, .under = CELL_UVP, .board = "2800" },
	// Max charge / discharge current: up to 100 A, as V21.02 takes (in QEMU:
	// 100000 taken, 100001 refused)
	{ .n = CHG_MA, .name = "Max charge current", .unit = "mA", .min = 1000, .max = 100000, .def = 40000,
	  .board = "40000" },
	{ .n = CHG_OC_S, .name = "Charge OCP delay", .unit = "s", .min = 2, .max = 600, .def = 60,
	  .board = "60" },
	{ .n = CHG_OC_REC_S, .name = "Charge OCP recovery", .unit = "s", .min = 2, .max = 600, .def = 60,
	  .board = "60" },
	{ .n = DSG_MA, .name = "Max discharge current", .unit = "mA", .min = 1000, .max = 100000, .def = 40000,
	  .board = "40000" },
	// min: the app's range (19.04: 10)
	{ .n = DSG_OC_S, .name = "Discharge OCP delay", .unit = "s", .min = 2, .max = 600, .def = 300,
	  .board = "300" },
	{ .n = DSG_OC_REC_S, .name = "Discharge OCP recovery", .unit = "s", .min = 2, .max = 600, .def = 60,
	  .board = "60" },
	{ .n = SCP_REC_S, .name = "SCP recovery", .unit = "s", .doc = "the charge over-current comparator too",
	  .min = 2, .max = 600, .def = 5, .board = "5" },
	{ .n = BAL_MA, .name = "Max balance current",
	  .unit = "real cell mA (board.h)",
	  .doc = "rated 1 A; 1.4 A measured at a 1.5 A limit (clamp meter)",
	  .min = 50, .max = 1500, .def = 1000, .board = "1000 (V21.02's)" },
	{ .n = CHG_OT, .name = "Charge OTP", .unit = "0.1 °C", .min = 300, .max = 800, .def = 700,
	  .over = CHG_OTR, .board = "700" },
	{ .n = CHG_OTR, .name = "Charge OTP recovery", .unit = "0.1 °C", .min = 300, .max = 800, .def = 600,
	  .under = CHG_OT, .over = CHG_UTR, .board = "600" },
	{ .n = DSG_OT, .name = "Discharge OTP", .unit = "0.1 °C", .min = 300, .max = 800, .def = 700,
	  .over = DSG_OTR, .board = "700" },
	{ .n = DSG_OTR, .name = "Discharge OTP recovery", .unit = "0.1 °C", .min = 300, .max = 800, .def = 600,
	  .under = DSG_OT, .board = "600" },
	{ .n = CHG_UT, .name = "Charge UTP", .unit = "0.1 °C", .min = -450, .max = 200, .def = 20,
	  .under = CHG_UTR, .board = "20" },
	{ .n = CHG_UTR, .name = "Charge UTP recovery", .unit = "0.1 °C", .min = -450, .max = 200, .def = 70,
	  .under = CHG_OTR, .over = CHG_UT, .board = "70" },
	{ .n = MOS_OT, .name = "MOS OTP", .unit = "0.1 °C", .min = 500, .max = 1100, .def = 800,
	  .over = MOS_OTR, .board = "800" },
	{ .n = MOS_OTR, .name = "MOS OTP recovery", .unit = "0.1 °C", .min = 500, .max = 1100, .def = 700,
	  .under = MOS_OT, .board = "700" },
	{ .n = CELL_COUNT, .name = "Cell count", .unit = "cells", .doc = "the original: 2..24",
	  .min = 2, .max = BOARD_CELLS, .def = BOARD_CELLS, .board = "4 (now 8)" },
	{ .n = CHG_ON, .name = "Charge switch", .unit = "0/1", .min = 0, .max = 1, .def = 1, .board = "1" },
	{ .n = DSG_ON, .name = "Discharge switch", .unit = "0/1",
	  .doc = "turned off and saved after repeated shorts, [docs/hardware.md](hardware.md)",
	  .min = 0, .max = 1, .def = 1, .board = "1" },
	// Unreadable: no balancing
	{ .n = BAL_ON, .name = "Balancer switch", .unit = "0/1", .min = 0, .max = 1, .def = 0, .board = "1" },
	// The SOC takes 0 as "none set" (fresh EEPROM): read it as is
	{ .n = CAPACITY_MAH, .name = "Nominal capacity", .unit = "mAh", .min = 2000, .max = 2000000,
	  .def = 30000, .read_own = true, .read_min = 0, .read_max = 2000000000, .read_def = 0,
	  .board = "30000" },
	{ .n = SCP_DELAY_US, .name = "SCP delay", .unit = "µs",
	  .doc = "the line must stay low this long, the charge comparator half of it",
	  .min = 0, .max = 1000000, .def = 1500, .board = "1500 (see below)" },
	{ .n = BAL_START_MV, .name = "Start balance voltage", .unit = "mV", .min = 1200, .max = 4400,
	  .def = 3000, .board = "3700" },
	// Its own command, per cell (jk_write.cpp)
	{ .n = WIRE_UOHM, .name = "Wire resistance, cell 1..32", .unit = "µΩ", .min = 0, .max = 2000000,
	  .def = 0, .count = 32, .app = false, .code = 0x23, .field = 34, .board = "0" },
	{ .n = ADDRESS, .name = "Device address", .min = 0, .max = 110, .def = 1, .code = 0x24, .field = 35,
	  .board = "1" },
	{ .n = PRECHARGE_S, .name = "Discharge precharge time", .unit = "s",
	  .doc = "the app's Dischrg. Pre. Chrg. T; 0: none", .min = 0, .max = 300, .def = 0,
	  .code = 0x25, .field = 36, .board = "0" },
};

/* The app's battery type presets, as the original 15.41's (its tables
 * at 0x080176b4, 0x08017590, 0x080177d8; it copies the whole settings
 * block but the address). This firmware sets only the cell voltages: capacity,
 * cell count, currents, delays, temperatures, switches, the balance
 * trigger and the wire resistances stay */
constexpr Preset PRESETS[] = {
	{ .code = 0x68, .name = "Li-ion", .v = {
		{ SLEEP_MV, 4150 }, { CELL_UVP, 2820 }, { CELL_UVPR, 2850 }, { CELL_OVP, 4200 },
		{ CELL_OVPR, 4170 }, { SOC100_MV, 4180 }, { SOC0_MV, 2840 }, { RCV_MV, 4190 },
		{ RFV_MV, 4100 }, { POWEROFF_MV, 2800 }, { BAL_START_MV, 3000 } } },
	{ .code = 0x69, .name = "LiFePO4", .v = {
		{ SLEEP_MV, 3500 }, { CELL_UVP, 2580 }, { CELL_UVPR, 2620 }, { CELL_OVP, 3650 },
		{ CELL_OVPR, 3580 }, { SOC100_MV, 3590 }, { SOC0_MV, 2600 }, { RCV_MV, 3600 },
		{ RFV_MV, 3500 }, { POWEROFF_MV, 2500 }, { BAL_START_MV, 3000 } } },
	{ .code = 0x6a, .name = "LTO", .v = {
		{ SLEEP_MV, 2500 }, { CELL_UVP, 1800 }, { CELL_UVPR, 1850 }, { CELL_OVP, 2700 },
		{ CELL_OVPR, 2640 }, { SOC100_MV, 2650 }, { SOC0_MV, 1840 }, { RCV_MV, 2680 },
		{ RFV_MV, 2550 }, { POWEROFF_MV, 1700 }, { BAL_START_MV, 2000 } } },
};

/* What the app offers besides the settings above (their field / code)
 * and the presets.
 * It shows a settings frame field only with its enable bit (frame 01,
 * 287..295: bit field + 1), and edits it only with its write command's
 * bit in the command support flags (device info, 150..181: bit =
 * command). These as the original 15.41 sends them, the handling here noted */

/* Enable bits (the original's: past bit 39 they don't match the app's
 * list; it seems to copy its command flags here) */
constexpr int APP_SHOW_EXTRA[] = { 40, 43, 45, 46, 47, 48, 50, 51, 52, 57 };

constexpr int APP_COMMANDS_EXTRA[] = {
	0x00,					// ? (not a command here)
	0x28, 0x2b, 0x2d, 0x2e, 0x2f,		// switch word bits (jk_write.cpp SWITCH_BIT)
	0x30, 0x32, 0x33, 0x34,
	0x39,					// smart sleep hours
	0x64, 0x67,				// voltage / current calibration
	0x6b,					// ? a timer: set to minutes from a setting, or off (not handled)
	0x6c,					// the app's clock (syslog.h)
	0x96, 0x97,				// device info / cell info requests
	0x9b, 0x9c, 0x9e, 0x9f, 0xa0, 0xa2,	// device info texts
	0xa1,					// system log (syslog.h)
	0xa5, 0xa6, 0xa8, 0xa9,			// ? not handled (0xa7, detail logs: left
						// out, so the app hides that menu)
	0xaa, 0xac, 0xad, 0xae, 0xaf,
	0xb2, 0xb3, 0xb4, 0xb5,
	0xc8,					// ? (the acknowledgement's code)
};

}
