#include <libopencm3/stm32/rcc.h>
#include <libopencm3/cm3/cortex.h>
#include <libopencm3/cm3/scb.h>
#include <libopencm3/cm3/vector.h>

#include <FreeRTOS.h>
#include <task.h>

#include "board.h"
#include "buzzer.h"
#include "ble.h"
#include "rs485.h"
#include "update.h"
#include "button.h"
#include "adc.h"
#include "aux.h"
#include "precharge.h"
#include "protect.h"
#include "balance.h"
#include "mosfet.h"
#include "resetinfo.h"
#include "log.h"
#include "shiftreg.h"
#include "settings.h"

/* The stock firmware-info header, at 0x200 of the image (jk-bms.ld.in):
 * what JK-BMS-MONITOR checks in a .jkbms. The version and
 * model are the device info's (model.h) */
struct FwInfo
{
	char version[16];
	char date[32];
	char time[32];
	char model[16];
	uint32_t type_id;
};
static_assert(sizeof(FwInfo) == 0x64, "stock's header layout");
__attribute__((section(".fwinfo"), used))
static const FwInfo fw_info = { BMS_SOFTWARE, __DATE__, __TIME__, BMS_MODEL, BMS_TYPE_ID };


static void buzz_task(void *)
{
	// Startup: three rising tones
	buzzer_beep(80, 2000);
	vTaskDelay(pdMS_TO_TICKS(40));
	buzzer_beep(80, 2700);
	vTaskDelay(pdMS_TO_TICKS(40));
	buzzer_beep(120, 3500);

	vTaskDelete(nullptr);
}


extern "C" void vApplicationStackOverflowHook(TaskHandle_t, char *name)
{
	cm_disable_interrupts();
	resetinfo_stack_overflow(name);
}


extern "C" void vAssertCalled(const char *, int line)
{
	cm_disable_interrupts();
	resetinfo_assert(line, (uint32_t)__builtin_return_address(0));
}


static const char *reset_cause(bool &watchdog)
{
	uint32_t csr = RCC_CSR;
	RCC_CSR |= RCC_CSR_RMVF;
	watchdog = csr & (RCC_CSR_IWDGRSTF | RCC_CSR_WWDGRSTF);

	if( csr & RCC_CSR_LPWRRSTF ) return "low power";
	if( csr & RCC_CSR_WWDGRSTF ) return "window watchdog";
	if( csr & RCC_CSR_IWDGRSTF ) return "watchdog";
	if( csr & RCC_CSR_SFTRSTF ) return "software";
	if( csr & RCC_CSR_PORRSTF ) return "power on";
	if( csr & RCC_CSR_PINRSTF ) return "reset pin";
	return "unknown";
}


int main()
{
	// Linked after the bootloader (update.h): the vectors are the application's
	SCB_VTOR = (uint32_t)&vector_table;

	// First thing: hold the power on, the button only powers the board while pressed
	shiftreg_init();

	// 16 MHz HSE / 2 * 9 = 72 MHz, APB1 36 MHz, APB2 72 MHz
	rcc_clock_setup_pll(&rcc_hse_configs[RCC_CLOCK_HSE16_72MHZ]);

	log_printf("JK BMS firmware, built " __DATE__ " " __TIME__);
	bool watchdog;
	log_printf("reset: %s", reset_cause(watchdog));
	// A fault or the watchdog last time: what the run left
	resetinfo_boot(watchdog);
	log_printf("cpu sleep: %s", CPU_SLEEP ? "on" : "off");
	update_stock_flag_clear();

#if READONLY
	// Read-only build (Makefile): a board whose hardware isn't known yet.
	// Only the power hold (above), Bluetooth and the console, the buzzer:
	// no ADC, MOSFETs, balancer, aux chip, protection or button. Their pins
	// stay as reset left them, inputs, and the 595 only holds the power and
	// the Bluetooth module. The EEPROM is only read
	log_printf("read-only build: no EEPROM writes, no measuring, no switching");
	buzzer_init();
	ble_start();
#else
	adc_init();
	// After adc_init: they take PB0 and PA7 back from analog mode
	mosfet_init();
#if NOSWITCH
	// Measuring build (Makefile): mosfet.cpp and shiftreg.cpp keep the
	// switches off; no balancer (PA7 / PA8 stay inputs)
	log_printf("no-switch build: MOSFETs, precharge, heater and balancer stay off");
#elif NOBALANCE
	// The balancer alone off (Makefile): PA7 / PA8 stay inputs,
	// shiftreg.cpp masks its 595 bit; no wire resistance scan
	log_printf("no-balance build: the balancer stays off");
#else
	balance_init();
#endif
	aux_init();
	precharge_init();
	protect_init();
	buzzer_init();
	ble_start();
	rs485_start();
	button_start();
#endif

	xTaskCreate(buzz_task, "buzz", 128, nullptr, 1, nullptr);
	vTaskStartScheduler();

	// Only reached when there is no heap for the idle task
	for( ;; );
}
