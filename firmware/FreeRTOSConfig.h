#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

#include <libopencm3/stm32/rcc.h>

#define configUSE_PREEMPTION			1
/* make SLEEP=1: the idle task sleeps the CPU (sleep.h) */
#ifndef CPU_SLEEP
#define CPU_SLEEP						0
#endif
#define configUSE_IDLE_HOOK				CPU_SLEEP
#define configUSE_TICK_HOOK				1	// protect.cpp: comparator trip delay
#define configUSE_TICKLESS_IDLE			0
#define configCPU_CLOCK_HZ				( ( unsigned long ) rcc_ahb_frequency )
#define configTICK_RATE_HZ				( ( TickType_t ) 1000 )
#define configMAX_PRIORITIES			( 5 )
#define configMINIMAL_STACK_SIZE		( ( unsigned short ) 96 )
/* The task stacks, mostly. ~340 bytes stay free at the lowest, while the
 * start-up tones play (console: heap) */
#define configTOTAL_HEAP_SIZE			( ( size_t ) 9536 )
#define configMAX_TASK_NAME_LEN			( 16 )
#define configUSE_TRACE_FACILITY		1
#define configUSE_16_BIT_TICKS			0
#define configIDLE_SHOULD_YIELD			1
#define configUSE_MUTEXES				1
#define configUSE_TIMERS				0
#define configUSE_CO_ROUTINES			0
#define configCHECK_FOR_STACK_OVERFLOW	2
#define configSUPPORT_DYNAMIC_ALLOCATION	1

#define INCLUDE_vTaskPrioritySet		1
#define INCLUDE_uxTaskPriorityGet		1
#define INCLUDE_vTaskDelete				1
#define INCLUDE_vTaskSuspend			1
#define INCLUDE_vTaskDelayUntil			1
#define INCLUDE_vTaskDelay				1
#define INCLUDE_xTaskGetSchedulerState	1

/* STM32F1 has 4 priority bits */
#define configPRIO_BITS					4
#define configKERNEL_INTERRUPT_PRIORITY			( 15 << ( 8 - configPRIO_BITS ) )
/* ISRs that call FreeRTOS API must have priority 5..15 */
#define configMAX_SYSCALL_INTERRUPT_PRIORITY	( 5 << ( 8 - configPRIO_BITS ) )

#ifdef __cplusplus
extern "C"
#endif
void vAssertCalled(const char *file, int line);
#define configASSERT( x ) if( ( x ) == 0 ) vAssertCalled( __FILE__, __LINE__ )

/* FreeRTOS handlers under libopencm3 vector table names */
#define vPortSVCHandler		sv_call_handler
#define xPortPendSVHandler	pend_sv_handler
#define xPortSysTickHandler	sys_tick_handler

#endif /* FREERTOS_CONFIG_H */
