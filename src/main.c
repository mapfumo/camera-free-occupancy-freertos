/**
 * @file main.c
 * @brief Step 3a of the FreeRTOS satellite: the VL53L5CX under FreeRTOS, in C.
 *
 * Two tasks:
 *
 *   tof     (priority 3)  powers the sensor, downloads its firmware, then
 *                          reads an 8x8 frame at 5 Hz and logs a summary
 *   monitor (priority 1)  every 5 s, stack high-water marks and heap
 *
 * Same sensor, same ULD (2.0.0), same bus speed and polling scheme as
 * coworkos's `fused_stream`, minus the AMG8833 (3b) and the model (A4).
 * Step 2b (commit c9f6adb) has the tasks-and-queue exercise this replaces.
 *
 * ## Why the sensor task has the highest priority
 *
 * The sensor sets the pace: it produces a frame every 200 ms, whether or not
 * anyone is ready. In A4, inference and telemetry will run BELOW it, fed
 * through a queue; if they fall behind, frames queue up (or drop, visibly)
 * rather than the sensor read being delayed. Rate-monotonic rule of thumb:
 * the more frequent and time-bound the job, the higher its priority.
 *
 * ## Polling, not an interrupt, for "frame ready" (for now)
 *
 * The SATEL's INT pin is not wired on this rig, and wiring it means working
 * next to the sensor head, which the model's accuracy depends on. So, like
 * the Rust firmware, the task asks the sensor "ready?" over I2C every 5 ms.
 * vTaskDelay(5) between asks means the CPU is free in between. Step 3c makes
 * the I2C transfers themselves interrupt-driven.
 */

#include "clock.h"
#include "i2c_bus.h"
#include "rtt.h"

#include "stm32u5xx_hal.h"

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include "vl53l5cx_api.h"

#define LED_PORT GPIOH
#define LED_RED GPIO_PIN_6   /* LD6: lit = error, task halted */
#define LED_GREEN GPIO_PIN_7 /* LD7: toggles on every frame */
#define LED_ON GPIO_PIN_RESET /* active low */
#define LED_OFF GPIO_PIN_SET

/* Words, not bytes. 512 words = 2 KiB for tof: a first guess with room,
 * because the ULD's call depth is unknown until measured. The monitor will
 * say what it really uses. */
#define TOF_STACK_WORDS 512u
#define MONITOR_STACK_WORDS 256u
#define TOF_PRIORITY 3u
#define MONITOR_PRIORITY 1u

#define TOF_ADDRESS_8BIT 0x52u /* ULD default; see vl53l5cx_platform.c */
#define RANGING_HZ 5u
#define ZONES 64u

/* Target statuses the ULD documents as a valid measurement (5 = range
 * valid, 9 = valid with large pulse). Same set as tools/compare_empty.py. */
#define STATUS_VALID_A 5u
#define STATUS_VALID_B 9u

static SemaphoreHandle_t log_mutex;
static TaskHandle_t tof_handle, monitor_handle;

/* The ULD's two big structs, STATIC rather than on the task's stack:
 * VL53L5CX_Configuration carries a ~1.4 KB scratch buffer and the results
 * are ~1.4 KB more. On a 2 KiB task stack they would overflow it outright;
 * as statics their size shows up in the link map, where RAM is counted,
 * instead of as a crash. Only the tof task touches them. */
static VL53L5CX_Configuration tof_dev;
static VL53L5CX_ResultsData tof_results;

/* ------------------------------------------------------------------------- */

static void log_lock(void) {
    (void)xSemaphoreTake(log_mutex, portMAX_DELAY);
}

static void log_unlock(void) {
    (void)xSemaphoreGive(log_mutex);
}

/* One complete line under the lock: "tof: <what> (status N)". */
static void log_status(const char *what, int status) {
    log_lock();
    rtt_print("tof: ");
    rtt_print(what);
    rtt_print(" (status ");
    rtt_print_int(status);
    rtt_println(")");
    log_unlock();
}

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

/* A task that cannot continue: red LED on, then block forever. Blocking
 * (not spinning, not returning) keeps the rest of the system, the monitor
 * in particular, running so the failure can be inspected. */
static void tof_give_up(const char *what, int status) {
    log_status(what, status);
    HAL_GPIO_WritePin(LED_PORT, LED_RED, LED_ON);
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

/* ------------------------------------------------------------------------- */

static void tof_task(void *arg) {
    (void)arg;

    if (!i2c_bus_init()) {
        tof_give_up("I2C1 init or bus recovery failed", -1);
    }

    tof_dev.platform.address = TOF_ADDRESS_8BIT;

    uint8_t alive = 0;
    uint8_t st = vl53l5cx_is_alive(&tof_dev, &alive);
    if (st != 0u || alive == 0u) {
        tof_give_up("not responding: check wiring and PWR_EN (PB0)", st);
    }

    log_status("alive; downloading firmware (~84 KB, several seconds)", 0);
    TickType_t t0 = xTaskGetTickCount();
    st = vl53l5cx_init(&tof_dev);
    if (st != 0u) {
        tof_give_up("vl53l5cx_init failed", st);
    }
    log_lock();
    rtt_print("tof: init done in ");
    rtt_print_int((int)(xTaskGetTickCount() - t0));
    rtt_println(" ms");
    log_unlock();

    /* Resolution before frequency: the ULD checks the rate against the
     * current resolution's maximum (15 Hz at 8x8), as fused_stream notes. */
    st = vl53l5cx_set_resolution(&tof_dev, VL53L5CX_RESOLUTION_8X8);
    if (st == 0u) {
        st = vl53l5cx_set_ranging_frequency_hz(&tof_dev, RANGING_HZ);
    }
    if (st == 0u) {
        st = vl53l5cx_start_ranging(&tof_dev);
    }
    if (st != 0u) {
        tof_give_up("configure / start_ranging failed", st);
    }
    log_status("ranging, 8x8 at 5 Hz", 0);

    uint32_t frame = 0;
    TickType_t last_frame = xTaskGetTickCount();

    for (;;) {
        /* "Ready?" over I2C (a short read). Between asks the task sleeps 5 ms,
         * so polling costs about 10% of the bus and almost none of the CPU. */
        uint8_t ready = 0;
        st = vl53l5cx_check_data_ready(&tof_dev, &ready);
        if (st != 0u) {
            tof_give_up("check_data_ready failed", st);
        }
        if (ready == 0u) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }

        TickType_t now = xTaskGetTickCount();
        TickType_t read_start = now;
        st = vl53l5cx_get_ranging_data(&tof_dev, &tof_results);
        if (st != 0u) {
            tof_give_up("get_ranging_data failed", st);
        }
        TickType_t read_ms = xTaskGetTickCount() - read_start;

        /* Summary rather than all 64 values: count valid zones, and the
         * distance at the four centre zones (rows 3-4, columns 3-4). With
         * VL53L5CX_NB_TARGET_PER_ZONE = 1, zone z's target is index z. */
        int valid = 0;
        for (uint32_t z = 0; z < ZONES; z++) {
            uint8_t s = tof_results.target_status[z];
            if (tof_results.nb_target_detected[z] > 0u &&
                (s == STATUS_VALID_A || s == STATUS_VALID_B)) {
                valid++;
            }
        }
        static const uint8_t centre[4] = {27, 28, 35, 36};

        HAL_GPIO_TogglePin(LED_PORT, LED_GREEN);

        /* Every 5th frame (once a second): 5 lines a second would bury the
         * monitor's report, and the interval is printed so a skipped frame
         * shows anyway. */
        if (frame % 5u == 0u) {
            log_lock();
            rtt_print("tof: frame ");
            rtt_print_int((int)frame);
            rtt_print(" +");
            rtt_print_int((int)(now - last_frame)); /* expect ~200 ms */
            rtt_print(" ms, read ");
            rtt_print_int((int)read_ms);
            rtt_print(" ms, valid ");
            rtt_print_int(valid);
            rtt_print("/64, centre mm");
            for (int i = 0; i < 4; i++) {
                rtt_print(" ");
                rtt_print_int(tof_results.distance_mm[centre[i]]);
            }
            rtt_println("");
            log_unlock();
        }
        last_frame = now;
        frame++;
    }
}

/* ------------------------------------------------------------------------- */

static void report_stack(const char *name, TaskHandle_t task, uint32_t depth_words) {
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
        vTaskDelay(pdMS_TO_TICKS(5000));
        log_lock();
        rtt_println("monitor: stack use (peak):");
        report_stack("tof    ", tof_handle, TOF_STACK_WORDS);
        report_stack("monitor", monitor_handle, MONITOR_STACK_WORDS);
        report_stack("idle   ", xTaskGetIdleTaskHandle(), configMINIMAL_STACK_SIZE);
        rtt_print("  heap free now ");
        rtt_print_int((int)xPortGetFreeHeapSize());
        rtt_print(" B, lowest ever ");
        rtt_print_int((int)xPortGetMinimumEverFreeHeapSize());
        rtt_println(" B");
        log_unlock();
    }
}

/* -------------------------------------------------------------------------
 * Hooks (unchanged from step 2b; see there for the reasoning)
 * ------------------------------------------------------------------------- */

static void halt(void) {
    __disable_irq();
    for (;;) {
    }
}

void vApplicationStackOverflowHook(TaskHandle_t task, char *task_name) {
    (void)task;
    __disable_irq();
    rtt_print("\r\n*** STACK OVERFLOW in task ");
    rtt_println(task_name);
    halt();
}

void vApplicationMallocFailedHook(void) {
    __disable_irq();
    rtt_println("\r\n*** MALLOC FAILED: configTOTAL_HEAP_SIZE too small");
    halt();
}

void freertos_assert_failed(const char *file, int line) {
    __disable_irq();
    rtt_print("\r\n*** configASSERT failed: ");
    rtt_print(file);
    rtt_print(":");
    rtt_print_int(line);
    rtt_println("");
    halt();
}

/* probe-rs halts on the fault before this prints; read CFSR at 0xE000ED28
 * directly in that case (NOTES, step 2b). Without a debugger it does print. */
void HardFault_Handler(void) {
    rtt_print("\r\n*** HardFault, CFSR=");
    rtt_print_hex(SCB->CFSR);
    rtt_print(" HFSR=");
    rtt_print_hex(SCB->HFSR);
    rtt_println("");
    halt();
}

/* ------------------------------------------------------------------------- */

static void create_or_halt(TaskFunction_t fn, const char *name, uint32_t stack_words,
                           UBaseType_t priority, TaskHandle_t *handle) {
    if (xTaskCreate(fn, name, (configSTACK_DEPTH_TYPE)stack_words, NULL, priority, handle) !=
        pdPASS) {
        rtt_print("xTaskCreate failed: ");
        rtt_println(name);
        halt();
    }
}

int main(void) {
    HAL_Init();
    clock_init();
    icache_init();
    rtt_init();
    leds_init();

    rtt_println("");
    rtt_println("freertos-u585 - step 3a: VL53L5CX under FreeRTOS");
    rtt_print("  SystemCoreClock: ");
    rtt_print_int((int)SystemCoreClock);
    rtt_print(" Hz, FreeRTOS ");
    rtt_print(tskKERNEL_VERSION_NUMBER);
    rtt_print(", ULD ");
    rtt_println(VL53L5CX_API_REVISION);
    rtt_println("");

    log_mutex = xSemaphoreCreateMutex();
    if (log_mutex == NULL) {
        rtt_println("mutex create failed");
        halt();
    }

    /* Nothing touches I2C here: the bus is set up inside the tof task,
     * because its power-up wait and the ULD's waits use vTaskDelay, which
     * only works once the scheduler runs. */
    create_or_halt(tof_task, "tof", TOF_STACK_WORDS, TOF_PRIORITY, &tof_handle);
    create_or_halt(monitor_task, "monitor", MONITOR_STACK_WORDS, MONITOR_PRIORITY,
                   &monitor_handle);

    vTaskStartScheduler();

    rtt_println("vTaskStartScheduler returned: heap too small for idle task");
    halt();
}
