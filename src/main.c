/**
 * @file main.c
 * @brief Step 3c of the FreeRTOS satellite: VL53L5CX + AMG8833 on interrupt-driven I2C.
 *
 * 3c changed i2c_bus.c, not this file's structure: transfers now block the
 * calling task on a notification from the I2C interrupt instead of spinning
 * (build with -DI2C_POLLED=ON for the 3b behaviour). This file gained the
 * monitor's CPU report, from FreeRTOS run-time stats (runtime_stats.c), so
 * the two builds can be compared.
 *
 * Three tasks:
 *
 *   tof     (priority 3)  powers the bus and the ToF, downloads its firmware,
 *                          starts the thermal task, then reads an 8x8 frame at
 *                          5 Hz and logs it paired with the latest thermal frame
 *   thermal (priority 2)  finds and starts the AMG8833, then reads it at 10 Hz
 *                          into a one-slot mailbox queue
 *   monitor (priority 1)  every 5 s: stacks, heap, and how long each sensor
 *                          waited for the shared bus
 *
 * Same sensors, ULD (2.0.0), bus speed and polling as coworkos's
 * `fused_stream`, minus the model (A4). Step 3a (commit 6ed4a75) had
 * the ToF alone; step 2b (c9f6adb) the tasks-and-queue exercise.
 *
 * ## One bus, two tasks
 *
 * fused_stream reads the two sensors one after the other in a single loop
 * (thermal first, then ToF), so they can never collide. Here each sensor has
 * its own task and its own rate, and i2c_bus's mutex makes them take turns.
 * The cost is waiting: while transfers are polled, a ToF frame read holds the
 * bus ~123 ms, so a thermal read that comes due then waits for it. The
 * monitor reports those waits; step 3c is measured against them.
 *
 * ## The mailbox: a queue of length 1
 *
 * The ToF loop wants "the newest thermal frame", not every frame. A queue
 * holding one item, written with xQueueOverwrite (never blocks, replaces
 * what is there) and read with xQueuePeek (copies, leaves it there), is
 * FreeRTOS's standard mailbox. The copy is the point: each task works on its
 * own copy, so nothing is shared and nothing can tear.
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
#include "runtime_stats.h"

#include "stm32u5xx_hal.h"

#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"

#include "amg8833.h"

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
#define THERMAL_STACK_WORDS 256u
#define TOF_PRIORITY 3u
#define THERMAL_PRIORITY 2u /* below tof: the ToF sets the system's pace */
#define MONITOR_PRIORITY 1u

#define THERMAL_PERIOD_MS 100u /* the sensor's own 10 Hz */
#define AMG_ATTEMPTS 3u        /* as fused_stream */

#define TOF_ADDRESS_8BIT 0x52u /* ULD default; see vl53l5cx_platform.c */
#define RANGING_HZ 5u
#define ZONES 64u

/* Target statuses the ULD documents as a valid measurement (5 = range
 * valid, 9 = valid with large pulse). Same set as tools/compare_empty.py. */
#define STATUS_VALID_A 5u
#define STATUS_VALID_B 9u

static SemaphoreHandle_t log_mutex;
static TaskHandle_t tof_handle, thermal_handle, monitor_handle;

/* One thermal frame as it travels through the mailbox (~140 bytes; the
 * queue copies it in and out). */
typedef struct {
    uint32_t seq;      /* frames read since start */
    TickType_t tick;   /* when the read finished */
    int16_t die_centi; /* sensor thermistor */
    int16_t px[AMG8833_PIXELS];
} thermal_frame_t;

static QueueHandle_t thermal_mailbox;

/* Written by the thermal task only; read by the monitor. Aligned 32-bit
 * loads and stores are single instructions on the M33, so no lock. */
static volatile uint16_t amg_addr8;     /* 0 until found */
static volatile uint32_t thermal_late;   /* periods that started late */
static volatile uint32_t thermal_max_gap; /* longest ms between frames; monitor resets */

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

/* One complete line under the lock: "<who>: <what> (status N)". */
static void log_status_from(const char *who, const char *what, int status) {
    log_lock();
    rtt_print(who);
    rtt_print(": ");
    rtt_print(what);
    rtt_print(" (status ");
    rtt_print_int(status);
    rtt_println(")");
    log_unlock();
}

static void log_status(const char *what, int status) {
    log_status_from("tof", what, status);
}

/* 2537 -> "25.37". By hand, because there is no printf (see rtt.h). */
static void print_centi(int centi) {
    if (centi < 0) {
        rtt_print("-");
        centi = -centi;
    }
    rtt_print_int(centi / 100);
    rtt_print(centi % 100 < 10 ? ".0" : ".");
    rtt_print_int(centi % 100);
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
static void give_up(const char *who, const char *what, int status) {
    log_status_from(who, what, status);
    HAL_GPIO_WritePin(LED_PORT, LED_RED, LED_ON);
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

static void tof_give_up(const char *what, int status) {
    give_up("tof", what, status);
}

/* -------------------------------------------------------------------------
 * thermal task
 * ------------------------------------------------------------------------- */

static void thermal_task(void *arg) {
    (void)arg;

    /* Started by tof right after i2c_bus_init, so its first transfers land
     * in the middle of the ToF's firmware download: the bus is shared from
     * the first moment, and the first monitor report shows what that costs. */
    uint16_t addr8 = 0;
    bool found = false;
    for (uint32_t attempt = 1; attempt <= AMG_ATTEMPTS && !found; attempt++) {
        found = amg8833_probe(&addr8);
        if (!found) {
            log_status_from("thermal", "no AMG8833 at 0x68/0x69, retrying", (int)attempt);
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
    if (!found) {
        give_up("thermal", "no AMG8833: check its 3.3 V wire (CLAUDE.md)", -1);
    }
    if (!amg8833_init(addr8)) {
        give_up("thermal", "AMG8833 init failed", -1);
    }
    amg_addr8 = addr8;
    log_lock();
    rtt_print("thermal: AMG8833 at ");
    rtt_print_hex(addr8 >> 1); /* 7-bit, as the datasheet and fused_stream say it */
    rtt_println(", 10 Hz");
    log_unlock();

    /* Static: only this task touches it, and it keeps 140 bytes off the
     * 1 KiB stack. */
    static thermal_frame_t frame;
    TickType_t wake = xTaskGetTickCount();

    for (;;) {
        /* xTaskDelayUntil, not vTaskDelay: a fixed 100 ms grid however long
         * the read took. It returns pdFALSE when the next slot has already
         * passed, i.e. this period started late (it waited for the bus). */
        if (xTaskDelayUntil(&wake, pdMS_TO_TICKS(THERMAL_PERIOD_MS)) == pdFALSE) {
            thermal_late++;
        }
        if (!amg8833_read_frame(addr8, frame.px) ||
            !amg8833_read_thermistor(addr8, &frame.die_centi)) {
            give_up("thermal", "AMG8833 read failed", -1);
        }
        TickType_t done = xTaskGetTickCount();
        if (frame.seq > 0u && (uint32_t)(done - frame.tick) > thermal_max_gap) {
            thermal_max_gap = (uint32_t)(done - frame.tick); /* ideal: 100 */
        }
        frame.tick = done;
        frame.seq++;
        (void)xQueueOverwrite(thermal_mailbox, &frame); /* never blocks */
    }
}

/* ------------------------------------------------------------------------- */

static void tof_task(void *arg) {
    (void)arg;

    if (!i2c_bus_init()) {
        tof_give_up("I2C1 init or bus recovery failed", -1);
    }

    /* The bus now exists: the thermal task can start. Created here rather
     * than in main() so it cannot touch the bus before it is set up. */
    if (xTaskCreate(thermal_task, "thermal", THERMAL_STACK_WORDS, NULL, THERMAL_PRIORITY,
                    &thermal_handle) != pdPASS) {
        tof_give_up("xTaskCreate(thermal) failed", -1);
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

        /* Pair BEFORE the ToF read: "now" is when the ToF frame was ready, so
         * the newest thermal frame at this moment is the closest match. The
         * read below takes ~123 ms, and the thermal frame would only age.
         * Same reasoning as fused_stream reading the AMG first. */
        static thermal_frame_t paired; /* tof task only */
        bool have_thermal = xQueuePeek(thermal_mailbox, &paired, 0) == pdTRUE;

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
            if (have_thermal) {
                int lo = paired.px[0], hi = paired.px[0];
                for (uint32_t i = 1; i < AMG8833_PIXELS; i++) {
                    if (paired.px[i] < lo) {
                        lo = paired.px[i];
                    }
                    if (paired.px[i] > hi) {
                        hi = paired.px[i];
                    }
                }
                rtt_print("      thermal #");
                rtt_print_int((int)paired.seq);
                rtt_print(" age ");
                rtt_print_int((int)(now - paired.tick));
                rtt_print(" ms, range ");
                print_centi(lo);
                rtt_print("..");
                print_centi(hi);
                rtt_print(" C, die ");
                print_centi(paired.die_centi);
                rtt_println(" C");
            } else {
                rtt_println("      thermal: none yet");
            }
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

/* Prints one device's mutex-wait window, fetched beforehand (see monitor). */
static void report_bus_waits(const char *name, bool have, const i2c_wait_stats_t *w) {
    rtt_print("  ");
    rtt_print(name);
    if (!have) {
        rtt_println(" no transfers yet");
        return;
    }
    rtt_print(" ");
    rtt_print_int((int)w->transfers);
    rtt_print(" transfers, ");
    rtt_print_int((int)w->waited);
    rtt_print(" waited, longest ");
    rtt_print_int((int)w->max_wait_ms);
    rtt_println(" ms");
}

/* "12.3%" from a part and a whole, in integers (no printf, no floats). */
static void print_percent(uint32_t part, uint32_t whole) {
    uint32_t permille = whole ? (uint32_t)(((uint64_t)part * 1000u) / whole) : 0u;
    rtt_print_int((int)(permille / 10u));
    rtt_print(".");
    rtt_print_int((int)(permille % 10u));
    rtt_print("%");
}

/* CPU use over the last window, from the kernel's per-task run-time counters
 * (1 us units, TIM2) plus the I2C ISR's own cycle count. All differences of
 * wrapping uint32 counters, so a TIM2 wrap mid-window costs nothing. */
static void report_cpu(void) {
    static uint32_t last_total, last_idle, last_tof, last_thermal;
    uint32_t total = runtime_stats_now();
    uint32_t idle = ulTaskGetIdleRunTimeCounter();
    uint32_t tof = ulTaskGetRunTimeCounter(tof_handle);
    uint32_t thermal = thermal_handle ? ulTaskGetRunTimeCounter(thermal_handle) : 0u;
    uint32_t isr_n, isr_cycles;
    i2c_bus_isr_stats(&isr_n, &isr_cycles);

    uint32_t d_total = total - last_total;
    rtt_print("monitor: cpu, last 5 s: tof ");
    print_percent(tof - last_tof, d_total);
    rtt_print(", thermal ");
    print_percent(thermal - last_thermal, d_total);
    rtt_print(", idle ");
    print_percent(idle - last_idle, d_total);
    rtt_println("");
    rtt_print("  I2C ISR ");
    print_percent(isr_cycles / 160u, d_total); /* cycles at 160 MHz -> us */
    rtt_print(" (");
    rtt_print_int((int)isr_n);
    rtt_print(" interrupts, avg ");
    rtt_print_int(isr_n ? (int)(isr_cycles / isr_n) : 0);
    rtt_println(" cycles), included in whichever task it interrupted");

    last_total = total;
    last_idle = idle;
    last_tof = tof;
    last_thermal = thermal;
}

static void monitor_task(void *arg) {
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        log_lock();
        rtt_println("monitor: stack use (peak):");
        report_stack("tof    ", tof_handle, TOF_STACK_WORDS);
        if (thermal_handle != NULL) {
            report_stack("thermal", thermal_handle, THERMAL_STACK_WORDS);
        }
        report_stack("monitor", monitor_handle, MONITOR_STACK_WORDS);
        report_stack("idle   ", xTaskGetIdleTaskHandle(), configMINIMAL_STACK_SIZE);
        rtt_print("  heap free now ");
        rtt_print_int((int)xPortGetFreeHeapSize());
        rtt_print(" B, lowest ever ");
        rtt_print_int((int)xPortGetMinimumEverFreeHeapSize());
        rtt_println(" B");
        log_unlock();

        /* Fetch the stats BEFORE taking the log lock: they take the bus
         * mutex, and holding one lock while waiting up to 123 ms for another
         * would stall every task that wants to print (tof included). Rule:
         * never wait for a lock while holding one, unless you must. */
        i2c_wait_stats_t tof_w, amg_w;
        bool have_tof = i2c_bus_wait_stats(TOF_ADDRESS_8BIT, &tof_w);
        uint16_t amg = amg_addr8;
        bool have_amg = amg != 0u && i2c_bus_wait_stats(amg, &amg_w);
        log_lock();
        rtt_println("monitor: bus waits, last 5 s:");
        report_bus_waits("tof    ", have_tof, &tof_w);
        report_bus_waits("thermal", have_amg, &amg_w);
        rtt_print("  thermal: longest gap between frames ");
        rtt_print_int((int)thermal_max_gap);
        rtt_print(" ms (ideal 100), periods started late ");
        rtt_print_int((int)thermal_late);
        rtt_println(" (total)");
        report_cpu();
        thermal_max_gap = 0; /* a racy reset can lose one sample; fine for a gauge */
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
#ifdef I2C_POLLED
    rtt_println("freertos-u585 - step 3c build, I2C POLLED (as step 3b)");
#else
    rtt_println("freertos-u585 - step 3c: VL53L5CX + AMG8833, interrupt-driven I2C");
#endif
    rtt_print("  SystemCoreClock: ");
    rtt_print_int((int)SystemCoreClock);
    rtt_print(" Hz, FreeRTOS ");
    rtt_print(tskKERNEL_VERSION_NUMBER);
    rtt_print(", ULD ");
    rtt_println(VL53L5CX_API_REVISION);
    rtt_println("");

    log_mutex = xSemaphoreCreateMutex();
    thermal_mailbox = xQueueCreate(1, sizeof(thermal_frame_t));
    if (log_mutex == NULL || thermal_mailbox == NULL) {
        rtt_println("mutex / mailbox create failed");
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
