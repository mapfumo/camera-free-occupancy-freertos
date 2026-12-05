/**
 * @file main.c
 * @brief Step 2b of the FreeRTOS satellite: the first real FreeRTOS program.
 *
 * Three tasks, a queue, a mutex:
 *
 *   ticker  (priority 2)  every 500 ms, sends a counter onto `tick_queue`
 *   led     (priority 1)  waits on `tick_queue`; sets the LEDs from each value
 *   monitor (priority 1)  every 5 s, reports each task's stack high-water
 *                          mark and the heap's low-water mark
 *
 *   ticker --[tick_queue, 4 x uint32_t]--> led
 *   all three --[log_mutex]--> RTT
 *
 * Read it against step 2a (`git diff f73c54e -- src/main.c`): the LED code is
 * the same, but nothing spins any more. Every task spends almost all its time
 * BLOCKED (waiting on a delay or a queue), and while all of them are blocked
 * the kernel runs the idle task. That is the difference from HAL_Delay, and
 * it is what lets a slow job and a time-critical job share one core.
 *
 * Compare with Embassy (coworkos firmware): there, a task gives up the CPU
 * only at an `.await`. Here the kernel can PREEMPT: the moment ticker's delay
 * expires, it interrupts led or monitor mid-instruction-stream, because it
 * has the higher priority. More responsive, and the reason shared data needs
 * a mutex here where Embassy often doesn't.
 *
 * Build with -DSTACK_OVERFLOW_TEST=ON to add a fourth task that overflows its
 * stack on purpose (see the bottom of this file).
 */

#include "clock.h"
#include "rtt.h"

#include "stm32u5xx_hal.h"

#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"

#define LED_PORT GPIOH
#define LED_RED GPIO_PIN_6   /* LD6 */
#define LED_GREEN GPIO_PIN_7 /* LD7 */
#define LED_ON GPIO_PIN_RESET /* active low */
#define LED_OFF GPIO_PIN_SET

/* Stack depths are in WORDS: 256 words = 1 KiB. A deliberately generous first
 * guess; the monitor task measures the real use, and the TODO says to size
 * from those numbers, not from this guess. */
#define TICKER_STACK_WORDS 256u
#define LED_STACK_WORDS 256u
#define MONITOR_STACK_WORDS 256u

/* Higher number = more urgent (the OPPOSITE of NVIC priorities, where 0 is
 * most urgent: a classic mix-up). 0 is the idle task. */
#define TICKER_PRIORITY 2u
#define LED_PRIORITY 1u
#define MONITOR_PRIORITY 1u

static QueueHandle_t tick_queue;
static SemaphoreHandle_t log_mutex;
static TaskHandle_t ticker_handle, led_handle, monitor_handle;

/* -------------------------------------------------------------------------
 * Logging: RTT shared by three tasks
 * ------------------------------------------------------------------------- */

/* rtt_write() is not safe to call from two tasks at once: it reads WrOff,
 * copies, then writes WrOff back. Preempted in between, two tasks write over
 * each other's bytes. Even where each call were safe, one log line is several
 * calls (rtt_print, rtt_print_int, rtt_println), and preemption between them
 * interleaves lines: "tick 4 at tick 5 at 2004 ms".
 *
 * A MUTEX, not a plain binary semaphore, because a mutex has priority
 * inheritance: if low-priority monitor holds it and high-priority ticker
 * wants it, monitor is temporarily raised to ticker's priority so it can
 * finish and release. Without that, a medium-priority task could keep monitor
 * from running and so block ticker indefinitely: priority inversion, the bug
 * that famously reset the Mars Pathfinder lander. */
static void log_lock(void) {
    /* portMAX_DELAY: wait as long as it takes. Logging is never worth giving
     * up on, and any wait here is one line's worth of memcpy. */
    (void)xSemaphoreTake(log_mutex, portMAX_DELAY);
}

static void log_unlock(void) {
    (void)xSemaphoreGive(log_mutex);
}

/* -------------------------------------------------------------------------
 * LEDs (same as step 2a)
 * ------------------------------------------------------------------------- */

static void leds_init(void) {
    __HAL_RCC_GPIOH_CLK_ENABLE();
    HAL_GPIO_WritePin(LED_PORT, LED_RED | LED_GREEN, LED_OFF);

    GPIO_InitTypeDef gpio = {0};
    gpio.Pin = LED_RED | LED_GREEN;
    gpio.Mode = GPIO_MODE_OUTPUT_PP;
    gpio.Pull = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(LED_PORT, &gpio);
}

/* -------------------------------------------------------------------------
 * Tasks
 * ------------------------------------------------------------------------- */

/* Every task function has this shape: void f(void *), and it must NEVER
 * return. Returning from a task jumps to the port's prvTaskExitError, which
 * asserts. (To end a task, it deletes itself; we never do.) */

static void ticker_task(void *arg) {
    (void)arg;
    uint32_t count = 0u;

    /* xTaskDelayUntil keeps a FIXED period: it wakes at last_wake + 500 ms,
     * however long the loop body took. vTaskDelay(500) would wait 500 ms
     * AFTER the body, so the period would drift by the body's run time. For
     * the A3 sensor loop (5 Hz) that difference is the whole point. */
    TickType_t last_wake = xTaskGetTickCount();

    for (;;) {
        /* Timeout 0: never block the producer. If led has fallen 4 values
         * behind, the queue is full and this value is dropped, and we say so.
         * The alternative, waiting, would make the fast loop as slow as the
         * slow one, which is what a queue is meant to prevent. */
        if (xQueueSend(tick_queue, &count, 0) != pdPASS) {
            log_lock();
            rtt_print("ticker: queue full, dropped ");
            rtt_print_int((int)count);
            rtt_println("");
            log_unlock();
        }
        count++;
        /* pdMS_TO_TICKS converts ms to ticks: a no-op at 1 kHz, but it keeps
         * the code right if configTICK_RATE_HZ ever changes. */
        (void)xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(500));
    }
}

static void led_task(void *arg) {
    (void)arg;
    uint32_t value;

    for (;;) {
        /* Blocks, using no CPU at all, until a value arrives. The queue COPIES
         * the uint32_t in and out: no pointer is shared between the tasks,
         * so there is nothing here that needs a lock. */
        if (xQueueReceive(tick_queue, &value, portMAX_DELAY) != pdPASS) {
            continue; /* cannot happen with portMAX_DELAY and INCLUDE_vTaskSuspend */
        }

        int even = (value % 2u) == 0u;
        HAL_GPIO_WritePin(LED_PORT, LED_RED, even ? LED_ON : LED_OFF);
        HAL_GPIO_WritePin(LED_PORT, LED_GREEN, even ? LED_OFF : LED_ON);

        log_lock();
        rtt_print("led: tick ");
        rtt_print_int((int)value);
        rtt_print(" at ");
        rtt_print_int((int)xTaskGetTickCount()); /* kernel tick, 1 ms */
        rtt_print(" ms (HAL ");
        rtt_print_int((int)HAL_GetTick()); /* TIM6 tick: should agree */
        rtt_println(" ms)");
        log_unlock();
    }
}

/* One line: "  name     used N of M words". */
static void report_stack(const char *name, TaskHandle_t task, uint32_t depth_words) {
    /* The high-water mark is the LEAST free stack ever seen, in words. The
     * kernel fills each stack with 0xA5 at creation; this counts how much of
     * that pattern is still untouched at the bottom. So it only knows about
     * code paths that have actually run: run every path before trusting it. */
    UBaseType_t free_words = uxTaskGetStackHighWaterMark(task);
    rtt_print("  ");
    rtt_print(name);
    rtt_print(" used ");
    rtt_print_int((int)(depth_words - free_words));
    rtt_print(" of ");
    rtt_print_int((int)depth_words);
    rtt_println(" words");
}

static void monitor_task(void *arg) {
    (void)arg;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5000)); /* a plain delay is fine: no fixed rate needed */

        log_lock();
        rtt_println("monitor: stack use (peak):");
        report_stack("ticker ", ticker_handle, TICKER_STACK_WORDS);
        report_stack("led    ", led_handle, LED_STACK_WORDS);
        report_stack("monitor", monitor_handle, MONITOR_STACK_WORDS);
        report_stack("idle   ", xTaskGetIdleTaskHandle(), configMINIMAL_STACK_SIZE);
        rtt_print("  heap free now ");
        rtt_print_int((int)xPortGetFreeHeapSize());
        rtt_print(" B, lowest ever ");
        rtt_print_int((int)xPortGetMinimumEverFreeHeapSize());
        rtt_print(" B of ");
        rtt_print_int((int)configTOTAL_HEAP_SIZE);
        rtt_println("");
        log_unlock();
    }
}

#ifdef STACK_OVERFLOW_TEST
/* Recurses with a 64-byte local array per call until it runs off the end of
 * its 128-word (512 B) stack. Expected on this core: the M33's hardware stack
 * limit (PSPLIM, set by the port per task) faults at the first write past the
 * end, so HardFault_Handler below reports CFSR with STKOF set (bit 20). The
 * software check (configCHECK_FOR_STACK_OVERFLOW 2) only runs at a context
 * switch, so on a part without PSPLIM it would be the hook that fires. */
static volatile uint32_t sink;

/* GCC rightly spots that this never ends (-Winfinite-recursion). It is the
 * point, so the warning is switched off for this one function only. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winfinite-recursion"
static void recurse(uint32_t depth) {
    volatile uint8_t buffer[64];
    buffer[0] = (uint8_t)depth;
    sink += buffer[0];
    recurse(depth + 1u);
    sink += buffer[63]; /* work after the call stops it becoming a loop */
}
#pragma GCC diagnostic pop

static void overflow_task(void *arg) {
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(3000)); /* let the normal output start first */
    log_lock();
    rtt_println("overflow: recursing until the stack runs out...");
    log_unlock();
    recurse(0u);
    for (;;) {
    }
}
#endif

/* -------------------------------------------------------------------------
 * Hooks: where the kernel reports that something is badly wrong
 * ------------------------------------------------------------------------- */

/* All three stop the system. There is no recovering from a corrupted stack
 * or heap, and carrying on hides the bug. Interrupts off first, so nothing
 * else runs and overwrites the evidence; RTT still works with interrupts off,
 * because it is only memory writes. */

static void halt(void) {
    __disable_irq();
    for (;;) {
    }
}

/* configCHECK_FOR_STACK_OVERFLOW: called at a context switch if the outgoing
 * task's stack pointer is past its stack, or the guard pattern at the end has
 * been written over. */
void vApplicationStackOverflowHook(TaskHandle_t task, char *task_name) {
    (void)task;
    __disable_irq();
    rtt_print("\r\n*** STACK OVERFLOW in task ");
    rtt_println(task_name);
    halt();
}

/* configUSE_MALLOC_FAILED_HOOK: pvPortMalloc ran out of heap (here, only
 * xTaskCreate / xQueueCreate allocate). */
void vApplicationMallocFailedHook(void) {
    __disable_irq();
    rtt_println("\r\n*** MALLOC FAILED: configTOTAL_HEAP_SIZE too small");
    halt();
}

/* configASSERT (FreeRTOSConfig.h): a kernel precondition failed. The most
 * likely one on this board, later: an ISR above priority 5 calling FromISR. */
void freertos_assert_failed(const char *file, int line) {
    __disable_irq();
    rtt_print("\r\n*** configASSERT failed: ");
    rtt_print(file);
    rtt_print(":");
    rtt_print_int(line);
    rtt_println("");
    halt();
}

/* Replaces the startup file's weak Default_Handler (a silent infinite loop)
 * for HardFault, so a crash says what kind it was. CFSR (Configurable Fault
 * Status Register) holds the reason bits: e.g. bit 20 STKOF = stack limit hit,
 * bit 17 INVSTATE, bit 16 UNDEFINSTR, bits 0-7 memory faults, 8-15 bus
 * faults. Look the value up in the Cortex-M33 Generic User Guide. */
void HardFault_Handler(void) {
    rtt_print("\r\n*** HardFault, CFSR=");
    rtt_print_hex(SCB->CFSR);
    rtt_print(" HFSR=");
    rtt_print_hex(SCB->HFSR);
    rtt_println("");
    halt();
}

/* -------------------------------------------------------------------------
 * main: set up, create, hand over
 * ------------------------------------------------------------------------- */

static void create_or_halt(TaskFunction_t fn, const char *name, uint32_t stack_words,
                           UBaseType_t priority, TaskHandle_t *handle) {
    /* xTaskCreate allocates the stack and the task control block from the
     * FreeRTOS heap; it fails only if that heap is too small. Checked, not
     * assumed: an unchecked failure is a task that silently never runs. */
    if (xTaskCreate(fn, name, (configSTACK_DEPTH_TYPE)stack_words, NULL, priority, handle) !=
        pdPASS) {
        rtt_print("xTaskCreate failed: ");
        rtt_println(name);
        halt();
    }
}

int main(void) {
    HAL_Init();    /* NVIC grouping; HAL tick on TIM6 (hal_timebase_tim6.c) */
    clock_init();  /* 160 MHz; must precede the scheduler: the port reads
                      SystemCoreClock once, to program SysTick */
    icache_init();
    rtt_init();
    leds_init();

    rtt_println("");
    rtt_println("freertos-u585 - step 2b: FreeRTOS, three tasks, a queue, a mutex");
    rtt_print("  SystemCoreClock: ");
    rtt_print_int((int)SystemCoreClock);
    rtt_println(" Hz");
    rtt_print("  FreeRTOS ");
    rtt_println(tskKERNEL_VERSION_NUMBER);
    rtt_println("");

    /* Created before the tasks that use them, and before the scheduler: then
     * no task can ever see a NULL handle. Both come from the FreeRTOS heap. */
    tick_queue = xQueueCreate(4, sizeof(uint32_t)); /* 4 slots, copied by value */
    log_mutex = xSemaphoreCreateMutex();
    if (tick_queue == NULL || log_mutex == NULL) {
        rtt_println("queue/mutex create failed");
        halt();
    }
    vQueueAddToRegistry(tick_queue, "tick_queue"); /* named in debugger views */

    create_or_halt(ticker_task, "ticker", TICKER_STACK_WORDS, TICKER_PRIORITY, &ticker_handle);
    create_or_halt(led_task, "led", LED_STACK_WORDS, LED_PRIORITY, &led_handle);
    create_or_halt(monitor_task, "monitor", MONITOR_STACK_WORDS, MONITOR_PRIORITY, &monitor_handle);
#ifdef STACK_OVERFLOW_TEST
    create_or_halt(overflow_task, "overflow", 128u, 1u, NULL);
#endif

    /* Starts SysTick, creates the idle task, and jumps into the highest-
     * priority ready task (ticker). It does not return while the scheduler
     * runs. Before this line there is one thread of execution (main); after
     * it, main's stack is never used again (the port reuses MSP for
     * interrupts). */
    vTaskStartScheduler();

    /* Only reached if the idle task could not be created: heap too small. */
    rtt_println("vTaskStartScheduler returned: heap too small for idle task");
    halt();
}
