#include <libopencm3/cm3/scb.h>
#include <libopencm3/stm32/f1/bkp.h>
#include <libopencm3/stm32/pwr.h>
#include <libopencm3/stm32/rcc.h>

#include <FreeRTOS.h>
#include <task.h>

#include "log.h"
#include "resetinfo.h"

/* BKP_DR2..10, 16 bits each */
#define R_MAGIC     BKP_DR2		// MAGIC: the rest is a record
#define R_KIND_STEP BKP_DR3		// low: fault (Kind), high: resetinfo::Step
#define R_PC_LO     BKP_DR4
#define R_PC_HI     BKP_DR5
#define R_CFSR_LO   BKP_DR6
#define R_CFSR_HI   BKP_DR7
#define R_SCP_EDGES BKP_DR8		// up to 0xffff
#define R_PASS_S    BKP_DR9		// s up, low 16 bits
#define R_EDGE_S    BKP_DR10
#define MAGIC       0xb0c5

enum Kind : uint8_t { NONE, NMI, HARD, MEM, BUS, USAGE, ASSERT, STACK };
static const char *const kind_name[] = { "", "NMI", "hard fault", "memory fault", "bus fault", "usage fault",
	"FreeRTOS assert", "stack overflow" };
static const char *const step_name[] = { "?", "idle", "settings", "cells", "check", "events" };

static bool unexpected;


static uint16_t seconds_up(TickType_t t)
{
	return (uint16_t)(t / configTICK_RATE_HZ);
}


void resetinfo_boot(bool watchdog)
{
	rcc_periph_clock_enable(RCC_PWR);
	rcc_periph_clock_enable(RCC_BKP);
	// Writable from here on: the fault handlers can't enable it
	pwr_disable_backup_domain_write_protect();

	bool valid = (R_MAGIC & 0xffff) == MAGIC;
	uint8_t kind = valid ? (uint8_t)(R_KIND_STEP & 0xff) : (uint8_t)NONE;
	if (kind > STACK)
		kind = HARD;
	unexpected = watchdog || kind;
	if (valid && unexpected) {
		uint32_t pc = (R_PC_HI & 0xffff) << 16 | (R_PC_LO & 0xffff);
		uint32_t cfsr = (R_CFSR_HI & 0xffff) << 16 | (R_CFSR_LO & 0xffff);
		if (kind == ASSERT) {
			log_printf("reset: after a %s, line %lu, called from %08lx", kind_name[kind],
				(unsigned long)cfsr, (unsigned long)pc);
		} else if (kind == STACK) {
			char name[5] = { (char)pc, (char)(pc >> 8), (char)(pc >> 16), (char)(pc >> 24), 0 };
			log_printf("reset: after a %s in task \"%s\"", kind_name[kind], name);
		} else if (kind) {
			log_printf("reset: after a %s at PC %08lx (CFSR %08lx)", kind_name[kind],
				(unsigned long)pc, (unsigned long)cfsr);
		}
		uint8_t step = (R_KIND_STEP >> 8) & 0xff;
		uint16_t edges = R_SCP_EDGES & 0xffff;
		log_printf("reset: protection's last pass at %u s up (step %s); short circuit interrupts %u%s",
			(unsigned)(R_PASS_S & 0xffff), step_name[step <= resetinfo::EVENTS ? step : 0],
			(unsigned)edges, edges ? "" : " (none)");
		if (edges)
			log_printf("reset: the last short circuit interrupt at %u s up", (unsigned)(R_EDGE_S & 0xffff));
	}

	// A new record
	R_KIND_STEP = 0;
	R_PC_LO = R_PC_HI = R_CFSR_LO = R_CFSR_HI = 0;
	R_SCP_EDGES = R_PASS_S = R_EDGE_S = 0;
	R_MAGIC = MAGIC;
}


bool resetinfo_unexpected()
{
	return unexpected;
}


void resetinfo_step(uint8_t step)
{
	R_KIND_STEP = (R_KIND_STEP & 0xff) | (uint32_t)step << 8;
	R_PASS_S = seconds_up(xTaskGetTickCount());
}


void resetinfo_scp_edge()
{
	uint32_t n = R_SCP_EDGES & 0xffff;
	if (n < 0xffff)
		R_SCP_EDGES = n + 1;
	// Not ...FromISR: this interrupt is above FreeRTOS's (protect.cpp,
	// scp_trip); a plain read of the 32-bit tick
	R_EDGE_S = seconds_up(xTaskGetTickCount());
}


static __attribute__((noreturn)) void save_and_reset(uint32_t kind, uint32_t a, uint32_t b)
{
	R_KIND_STEP = (R_KIND_STEP & 0xff00) | kind;
	R_PC_LO = a & 0xffff;
	R_PC_HI = a >> 16;
	R_CFSR_LO = b & 0xffff;
	R_CFSR_HI = b >> 16;
	scb_reset_system();
}


void resetinfo_assert(int line, uint32_t caller)
{
	save_and_reset(ASSERT, caller, (uint32_t)line);
}


void resetinfo_stack_overflow(const char *task)
{
	uint32_t name = 0;
	for (int i = 0; i < 4 && task && task[i]; ++i)
		name |= (uint32_t)(uint8_t)task[i] << (8 * i);
	save_and_reset(STACK, name, 0);
}


/* From the handlers below: the stacked frame (r0..r3, r12, lr, pc, xpsr).
 * No FreeRTOS, no log: registers only, then a reset (the log line comes
 * at the next boot) */
extern "C" __attribute__((used, noreturn)) void resetinfo_fault(const uint32_t *frame, uint32_t kind)
{
	save_and_reset(kind, frame[6], SCB_CFSR);
}

/* libopencm3's weak handlers (they loop for ever): the frame is on the
 * task's stack (PSP) or the main one (MSP), as EXC_RETURN bit 2 says */
#define FAULT_HANDLER(name, kind) \
	extern "C" __attribute__((naked)) void name() \
	{ \
		__asm volatile("tst lr, #4\n\t" \
			"ite eq\n\t" \
			"mrseq r0, msp\n\t" \
			"mrsne r0, psp\n\t" \
			"movs r1, #" #kind "\n\t" \
			"b resetinfo_fault\n\t"); \
	}

FAULT_HANDLER(nmi_handler, 1)
FAULT_HANDLER(hard_fault_handler, 2)
FAULT_HANDLER(mem_manage_handler, 3)
FAULT_HANDLER(bus_fault_handler, 4)
FAULT_HANDLER(usage_fault_handler, 5)
