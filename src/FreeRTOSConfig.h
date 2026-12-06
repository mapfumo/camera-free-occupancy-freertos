/**
 * @file FreeRTOSConfig.h
 * @brief Kernel configuration for the STM32U585 (Cortex-M33, FPU, TrustZone off).
 *
 * FreeRTOS has no defaults worth trusting for a real board: every port reads
 * this file, and a wrong value here usually compiles fine and fails later, at
 * run time, somewhere unrelated. So every line below says why it has its value.
 *
 * Sizes are in WORDS (4 bytes on this core) wherever FreeRTOS says "stack
 * depth". That one catches everybody once: 128 means 512 bytes.
 */

#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

/* The kernel's .c files include this file too, and they must not see C-only
 * declarations from the assembler side of the port. __ASSEMBLER__ is defined
 * by GCC when it preprocesses a .S file. */
#ifndef __ASSEMBLER__
#include <stdint.h>
/* Set by clock_init() to 160 MHz (CMSIS global, updated by the HAL). Reading
 * the variable rather than writing 160000000 here means a clock change in one
 * place cannot silently desynchronise the kernel tick. Read once, when the
 * scheduler starts: so clock_init() must run BEFORE vTaskStartScheduler(). */
extern uint32_t SystemCoreClock;
#endif

/* =========================================================================
 * Port: what kind of Cortex-M33 this is
 * ========================================================================= */

/* The port refuses to compile without these three (portmacrocommon.h).
 *
 * FPU: the M33 here has one and the build uses -mfloat-abi=hard, so tasks
 * use FPU registers and the kernel must save them on a context switch.
 * Getting this wrong (0 with a hard-float build) corrupts floats in one task
 * whenever another task runs. The inference code is all floats. */
#define configENABLE_FPU 1
/* MPU: memory protection between tasks. Valuable, but a second learning curve
 * on top of the first; it is a later experiment, not a default. */
#define configENABLE_MPU 0
/* TrustZone: this board's option bytes leave it disabled (TZEN = 0), which is
 * why the build uses the ARM_CM33_NTZ ("non-TrustZone") port. */
#define configENABLE_TRUSTZONE 0
/* With TZEN = 0 the core runs without the security extension, i.e. this is
 * the port's mode 3, "non-secure side only" (see port.c). If the very first
 * context switch HardFaults, this and TZEN are the first things to check. */
#define configRUN_FREERTOS_SECURE_ONLY 0
/* Pointer authentication / branch target identification: Armv8.1-M features,
 * not on the M33. Defined to 0 rather than left out so -Wundef stays quiet. */
#define configENABLE_PAC 0
#define configENABLE_BTI 0

/* =========================================================================
 * Scheduler
 * ========================================================================= */

/* Preemptive: when a higher-priority task becomes ready (a queue receives
 * data, a delay expires), it runs NOW, not when the current task yields.
 * This is the big behavioural difference from Embassy, whose tasks only give
 * up the CPU at an .await. */
#define configUSE_PREEMPTION 1
/* Equal-priority ready tasks share the CPU tick by tick. */
#define configUSE_TIME_SLICING 1
/* Use the CLZ instruction to find the highest ready priority in one cycle,
 * rather than a loop. The M33 has it (Armv8-M Mainline). Limits priorities to
 * 32, far more than needed. The port would default to 1 anyway; written down
 * so the choice is visible. */
#define configUSE_PORT_OPTIMISED_TASK_SELECTION 1

/* 1 kHz: vTaskDelay(pdMS_TO_TICKS(n)) is then n ticks, exactly, and the tick
 * matches the HAL's 1 ms. Higher rates cost interrupts for nothing here. */
#define configTICK_RATE_HZ 1000
#define configCPU_CLOCK_HZ (SystemCoreClock)
/* 32-bit tick: wraps after 49.7 days at 1 kHz, and the kernel handles the wrap.
 * (16-bit would wrap every 65 s: fine for the kernel, a trap for app code.) */
#define configTICK_TYPE_WIDTH_IN_BITS TICK_TYPE_WIDTH_32_BITS

/* Priorities 0 (idle) .. 6. Few on purpose: every extra level is a design
 * decision someone has to justify. Planned use, for A3/A4:
 *   1 telemetry  2 inference  3 sensor reads  4 (reserve) */
#define configMAX_PRIORITIES 7

/* Idle task stack, in words: 128 words = 512 bytes. Measured later with
 * uxTaskGetStackHighWaterMark, per the TODO, not trusted as is. */
#define configMINIMAL_STACK_SIZE 128
#define configMAX_TASK_NAME_LEN 12

/* =========================================================================
 * Memory
 * ========================================================================= */

/* heap_4: first fit with coalescing of freed blocks, inside one static array
 * of this size. 32 KB is generous for a blinky and still 4% of RAM; the
 * high-water mark (xPortGetMinimumEverFreeHeapSize) will say how generous. */
#define configSUPPORT_DYNAMIC_ALLOCATION 1
#define configSUPPORT_STATIC_ALLOCATION 0
#define configTOTAL_HEAP_SIZE (32u * 1024u)

/* =========================================================================
 * Interrupt priorities: the part that corrupts kernels
 * ========================================================================= */

/* The U585 implements 4 priority bits (__NVIC_PRIO_BITS = 4): 16 levels,
 * 0 highest, 15 lowest, stored in the TOP 4 bits of an 8-bit field. So
 * "priority 5" is the byte 0x50. The macros below are byte values, shifted. */
#define configPRIO_BITS 4

/* Lowest priority, for the kernel's own interrupts (SysTick, PendSV). The
 * CM33 port actually hard-codes 255 for these; set to match for clarity. */
#define configLIBRARY_LOWEST_INTERRUPT_PRIORITY 15
#define configKERNEL_INTERRUPT_PRIORITY (configLIBRARY_LOWEST_INTERRUPT_PRIORITY << (8 - configPRIO_BITS))

/* THE rule: an interrupt that calls any ...FromISR() function must have a
 * priority NUMBER >= 5 (i.e. be equally or less urgent than 5). The kernel
 * masks interrupts 5..15 while it updates its lists; 0..4 are never masked,
 * so they keep their latency but must never touch the kernel.
 *
 * The trap: NVIC priority defaults to 0 (the most urgent) at reset. So an
 * I2C or EXTI interrupt you forgot to configure is at 0, calls
 * xQueueSendFromISR, and corrupts the ready lists. Nothing fails at that
 * moment; something fails minutes later in a task that did nothing wrong.
 * configASSERT below catches it at the call, IF asserts are on. They are. */
#define configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY 5
#define configMAX_SYSCALL_INTERRUPT_PRIORITY (configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY << (8 - configPRIO_BITS))
/* The masking is done with the BASEPRI register: writing 0x50 to it blocks
 * every interrupt at 0x50 and below in urgency, and nothing above. */

/* =========================================================================
 * Debugging aids: on from the start, per the TODO
 * ========================================================================= */

/* Method 2: on every context switch, check the outgoing task's stack pointer
 * AND that the last 16 bytes of its stack still hold the fill pattern. Costs
 * a few cycles per switch; catches most overflows close to where they happen,
 * by calling vApplicationStackOverflowHook (written in main.c in step 2b).
 * The M33 also has PSPLIM, a hardware stack limit the port sets per task, so
 * a hard overflow faults immediately; method 2 catches the near-misses. */
#define configCHECK_FOR_STACK_OVERFLOW 2

/* pvPortMalloc returning NULL calls vApplicationMallocFailedHook instead of
 * letting xTaskCreate quietly return an error nobody checks. */
#define configUSE_MALLOC_FAILED_HOOK 1

/* Task numbers, uxTaskGetSystemState, and the extra info debuggers show. */
#define configUSE_TRACE_FACILITY 1
#define configUSE_STATS_FORMATTING_FUNCTIONS 0 /* vTaskList needs sprintf: later */
#define configRECORD_STACK_HIGH_ADDRESS 1      /* lets a debugger draw each task's stack */

/* configASSERT: the kernel checks its preconditions (including the interrupt
 * priority rule above) with this. On failure: stop everything, at a spot a
 * debugger can see. The file/line arrive as the halted function's arguments.
 * Never compile it out during development: an assert that fires is a bug
 * found; a disabled one is the same bug found later, somewhere else. */
#ifndef __ASSEMBLER__
void freertos_assert_failed(const char *file, int line);
#endif
#define configASSERT(x)                                   \
    do {                                                  \
        if ((x) == 0) {                                   \
            freertos_assert_failed(__FILE__, __LINE__);   \
        }                                                 \
    } while (0)

/* =========================================================================
 * Features: only what A2 uses (each one adds code)
 * ========================================================================= */

#define configUSE_IDLE_HOOK 0
#define configUSE_TICK_HOOK 0
#define configUSE_MUTEXES 1             /* A3: the shared I2C bus, priority inheritance */
#define configUSE_RECURSIVE_MUTEXES 0
#define configUSE_COUNTING_SEMAPHORES 1 /* A2: "a semaphore" */
#define configUSE_TASK_NOTIFICATIONS 1  /* A3: frame-ready from the ISR, cheapest signal */
#define configUSE_QUEUE_SETS 0
#define configQUEUE_REGISTRY_SIZE 8     /* names queues for the debugger; no runtime cost */
#define configUSE_TIMERS 0              /* software timers: a daemon task we don't need yet */
#define configUSE_CO_ROUTINES 0         /* legacy */
#define configUSE_NEWLIB_REENTRANT 0    /* no printf/malloc from newlib in tasks */
/* Run-time stats (A3 step 3c): per-task CPU time, counted in 1 us units of
 * TIM2 (runtime_stats.c), for the polled-vs-interrupt comparison and the
 * Gate 6 CPU-load number. Costs one timer read per context switch. */
#define configGENERATE_RUN_TIME_STATS 1
#ifndef __ASSEMBLER__
void runtime_stats_timer_init(void);
uint32_t runtime_stats_now(void);
#endif
#define portCONFIGURE_TIMER_FOR_RUN_TIME_STATS() runtime_stats_timer_init()
#define portGET_RUN_TIME_COUNTER_VALUE() runtime_stats_now()

/* Which optional API functions to compile in. */
#define INCLUDE_vTaskDelay 1
#define INCLUDE_xTaskDelayUntil 1       /* fixed-rate loops: the 5 Hz sensor cadence */
#define INCLUDE_vTaskDelete 0
#define INCLUDE_vTaskSuspend 1          /* also makes portMAX_DELAY mean "forever" */
#define INCLUDE_uxTaskPriorityGet 1
#define INCLUDE_vTaskPrioritySet 0
#define INCLUDE_uxTaskGetStackHighWaterMark 1
#define INCLUDE_xTaskGetSchedulerState 1
#define INCLUDE_xTaskGetCurrentTaskHandle 1
#define INCLUDE_xTaskGetIdleTaskHandle 1    /* the monitor reports idle's stack too */

/* =========================================================================
 * Handler names
 * ========================================================================= */

/* Nothing to map: the CM33 port defines SysTick_Handler, PendSV_Handler and
 * SVC_Handler under exactly the names the startup file's vector table uses
 * (older ports used vPortSVCHandler etc. and needed #defines here). So
 * SysTick belongs to the kernel, and the HAL's tick runs on TIM6 instead
 * (src/hal_timebase_tim6.c). */

#endif /* FREERTOS_CONFIG_H */
