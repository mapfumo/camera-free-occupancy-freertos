/**
 * @file i2c_bus.c
 * @brief I2C1 through the HAL, guarded by a FreeRTOS mutex.
 *
 * Compare coworkos firmware: `src/i2c_recovery.rs` (recovery),
 * `src/vl53l5cx/platform.rs` (transfers), and the start of
 * `src/bin/fused_stream.rs` (power and bus set-up). Same steps, same order.
 *
 * ## Interrupt-driven transfers (step 3c)
 *
 * Steps 3a/3b used HAL_I2C_Mem_Read/Write, which POLL: the calling task
 * spins on status flags until the transfer ends. A 64-zone ToF frame is
 * ~1.4 KB, ~123 ms at 100 kHz, all of it spinning; at priority 3 that kept
 * the thermal task off the CPU entirely (NOTES, step 3b: "starvation, not
 * contention").
 *
 * Now a transfer is started with HAL_I2C_Mem_Read_IT/Write_IT, which
 * returns at once. The I2C peripheral raises an interrupt per byte; the
 * HAL's handler feeds or drains the data register, and when the last byte
 * is done it calls HAL_I2C_MemRxCpltCallback (or Tx, or Error). That
 * callback, still in the interrupt, gives the waiting task a notification.
 * Meanwhile the task sits in ulTaskNotifyTake: BLOCKED, using no CPU, and
 * the scheduler runs whatever else is ready.
 *
 *   task                         I2C1 interrupt (priority 6)
 *   ----                         ---------------------------
 *   take mutex
 *   start Mem_Read_IT  -------->  byte, byte, byte ... last byte
 *   ulTaskNotifyTake (blocked)          |
 *        :  other tasks run             v
 *        <------------------------  vTaskNotifyGiveFromISR
 *   give mutex
 *
 * A task notification rather than a semaphore: it is a field in the task's
 * own control block, so no object to create, and the kernel documents it as
 * the fastest way to wake one specific task from an ISR. Its limit (one
 * receiver) fits: exactly one task waits on a transfer, the mutex holder.
 *
 * ## The interrupt-priority rule
 *
 * An ISR that calls a FromISR function must have a priority numerically >=
 * configMAX_SYSCALL_INTERRUPT_PRIORITY (5 on the 0-15 scale). More urgent
 * ISRs (0-4) run even inside the kernel's critical sections, so they must
 * never touch kernel data. Priority 6 obeys the rule. Break it and the port
 * catches it: vPortValidateInterruptPriority fails a configASSERT on the
 * first FromISR call (tested, see NOTES step 3c).
 *
 * -DI2C_POLLED=ON (CMake) builds the old polled path, for comparison.
 */

#include "i2c_bus.h"

#include "stm32u5xx_hal.h"

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

/* PB0 = ARDUINO A5 = the SATEL's PWR_EN (its on-board LDO's enable; off by
 * default). Without it the ToF sensor is unpowered, and an unpowered SATEL
 * clamps SDA/SCL low, taking the AMG8833 off the bus with it. */
#define TOF_PWR_PORT GPIOB
#define TOF_PWR_PIN GPIO_PIN_0

#define I2C_PORT GPIOB
#define I2C_SCL_PIN GPIO_PIN_8
#define I2C_SDA_PIN GPIO_PIN_9

/* I2C1's TIMINGR for 100 kHz from a 160 MHz kernel clock (PCLK1). The
 * reference manual's timing table stops at 48 MHz; this is its 16 MHz,
 * 100 kHz row (0x30420F13) scaled to a 100 ns prescaled tick:
 *
 *   PRESC  15 -> tick = (15 + 1) / 160 MHz = 100 ns
 *   SCLL   49 -> SCL low  (49 + 1) x 100 ns = 5.0 us   (spec: >= 4.7 us)
 *   SCLH   39 -> SCL high (39 + 1) x 100 ns = 4.0 us   (spec: >= 4.0 us)
 *   SDADEL  5 -> data hold  500 ns                     (spec: 0 .. 3.45 us)
 *   SCLDEL 12 -> data setup 1.3 us                     (spec: >= 250 ns)
 *
 * Period 9 us plus sync and rise time: just under 100 kHz, as it should be.
 * Layout: PRESC[31:28] SCLDEL[23:20] SDADEL[19:16] SCLH[15:8] SCLL[7:0]. */
#define I2C1_TIMING_100KHZ 0xF0C52731u

static I2C_HandleTypeDef i2c1;
static SemaphoreHandle_t bus_mutex;

#ifndef I2C_POLLED
/* 0-15, lower = more urgent; must be >= 5 (see the file comment). Override
 * with -DI2C_IRQ_PRIORITY=2 to watch configASSERT catch the mistake. */
#ifndef I2C_IRQ_PRIORITY
#define I2C_IRQ_PRIORITY 6u
#endif

/* Set (under the mutex) before a transfer starts, read by the ISR. */
static TaskHandle_t volatile waiting_task;
static volatile bool transfer_ok;

/* Time spent inside the I2C interrupt handlers, in CPU cycles (DWT CYCCNT,
 * see runtime_stats.c). Written only by the ISR; read and reset by
 * i2c_bus_isr_stats in a critical section. */
static volatile uint32_t isr_count;
static volatile uint32_t isr_cycles;
#endif

/* ---------------------------------------------------------------------------
 * Stuck-bus recovery
 * ---------------------------------------------------------------------------
 *
 * If the MCU resets mid-read (a reflash, a probe-rs run killed by timeout),
 * the slave may be part-way through sending a byte and holding SDA low,
 * waiting for clocks that never come. The I2C peripheral then sees a busy
 * bus and every transfer fails. The standard cure (NXP UM10204, 3.1.16):
 * drive SCL by hand, up to 9 pulses, until the slave finishes its byte and
 * releases SDA; then send a STOP. Same as i2c_recovery.rs, which needed it. */

/* ~5 us at 160 MHz, half a 100 kHz clock period. A busy-wait is right here:
 * this runs once, before anything else wants the CPU, and vTaskDelay's 1 ms
 * resolution is 200x too coarse. */
static void half_period(void) {
    for (volatile uint32_t i = 0; i < 200u; i++) {
    }
}

static bool bus_recover(void) {
    GPIO_InitTypeDef gpio = {0};
    gpio.Pin = I2C_SCL_PIN | I2C_SDA_PIN;
    gpio.Mode = GPIO_MODE_OUTPUT_OD; /* open-drain, as I2C requires: we only
                                        ever pull low; the pull-ups pull high */
    gpio.Pull = GPIO_NOPULL;         /* the SATEL carrier has the pull-ups */
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_WritePin(I2C_PORT, I2C_SCL_PIN | I2C_SDA_PIN, GPIO_PIN_SET); /* released */
    HAL_GPIO_Init(I2C_PORT, &gpio);
    half_period();

    if (HAL_GPIO_ReadPin(I2C_PORT, I2C_SDA_PIN) == GPIO_PIN_RESET) {
        for (int n = 0; n < 9; n++) {
            HAL_GPIO_WritePin(I2C_PORT, I2C_SCL_PIN, GPIO_PIN_RESET);
            half_period();
            HAL_GPIO_WritePin(I2C_PORT, I2C_SCL_PIN, GPIO_PIN_SET);
            half_period();
            if (HAL_GPIO_ReadPin(I2C_PORT, I2C_SDA_PIN) == GPIO_PIN_SET) {
                break; /* slave let go */
            }
        }
    }

    /* STOP: SDA rising while SCL is high. Leaves every slave idle. */
    HAL_GPIO_WritePin(I2C_PORT, I2C_SCL_PIN, GPIO_PIN_RESET);
    half_period();
    HAL_GPIO_WritePin(I2C_PORT, I2C_SDA_PIN, GPIO_PIN_RESET);
    half_period();
    HAL_GPIO_WritePin(I2C_PORT, I2C_SCL_PIN, GPIO_PIN_SET);
    half_period();
    HAL_GPIO_WritePin(I2C_PORT, I2C_SDA_PIN, GPIO_PIN_SET);
    half_period();

    return HAL_GPIO_ReadPin(I2C_PORT, I2C_SDA_PIN) == GPIO_PIN_SET &&
           HAL_GPIO_ReadPin(I2C_PORT, I2C_SCL_PIN) == GPIO_PIN_SET;
}

/* ---------------------------------------------------------------------------
 * Init
 * --------------------------------------------------------------------------- */

bool i2c_bus_init(void) {
    __HAL_RCC_GPIOB_CLK_ENABLE();

    /* 1. Power the ToF first, and give its LDO and boot time to settle. The
     *    Rust firmware waits 100 ms here too. */
    HAL_GPIO_WritePin(TOF_PWR_PORT, TOF_PWR_PIN, GPIO_PIN_SET);
    GPIO_InitTypeDef pwr = {0};
    pwr.Pin = TOF_PWR_PIN;
    pwr.Mode = GPIO_MODE_OUTPUT_PP;
    pwr.Pull = GPIO_NOPULL;
    pwr.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(TOF_PWR_PORT, &pwr);
    vTaskDelay(pdMS_TO_TICKS(100));

    /* 2. Free the bus while the pins are still plain GPIO. */
    if (!bus_recover()) {
        return false;
    }

    /* 3. Hand the pins to I2C1: alternate function 4, open-drain. */
    GPIO_InitTypeDef gpio = {0};
    gpio.Pin = I2C_SCL_PIN | I2C_SDA_PIN;
    gpio.Mode = GPIO_MODE_AF_OD;
    gpio.Pull = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_LOW; /* 100 kHz needs no fast edges */
    gpio.Alternate = GPIO_AF4_I2C1;
    HAL_GPIO_Init(I2C_PORT, &gpio);

    /* 4. Clock the peripheral from PCLK1 (the reset default, made explicit
     *    because I2C1_TIMING_100KHZ assumes 160 MHz). */
    __HAL_RCC_I2C1_CONFIG(RCC_I2C1CLKSOURCE_PCLK1);
    __HAL_RCC_I2C1_CLK_ENABLE();

    i2c1.Instance = I2C1;
    i2c1.Init.Timing = I2C1_TIMING_100KHZ;
    i2c1.Init.OwnAddress1 = 0; /* we are the controller; no own address */
    i2c1.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
    i2c1.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
    i2c1.Init.OwnAddress2 = 0;
    i2c1.Init.OwnAddress2Masks = I2C_OA2_NOMASK;
    i2c1.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
    i2c1.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE; /* let slaves stretch the clock:
                                                        the VL53L5CX does */
    if (HAL_I2C_Init(&i2c1) != HAL_OK) {
        return false;
    }

#ifndef I2C_POLLED
    /* Two vectors: events (bytes, completion) and errors (NACK, bus error,
     * arbitration loss). Same priority, so one never preempts the other
     * mid-transfer. Sub-priority is unused: FreeRTOS wants all 4 bits as
     * preemption priority, which is how HAL_Init leaves the grouping. */
    HAL_NVIC_SetPriority(I2C1_EV_IRQn, I2C_IRQ_PRIORITY, 0);
    HAL_NVIC_SetPriority(I2C1_ER_IRQn, I2C_IRQ_PRIORITY, 0);
    HAL_NVIC_EnableIRQ(I2C1_EV_IRQn);
    HAL_NVIC_EnableIRQ(I2C1_ER_IRQn);
#endif

    /* 5. The mutex. Created here, not in main(), so the bus and its lock
     *    come into existence together and no task can see one without the
     *    other. A mutex (not a binary semaphore) for priority inheritance:
     *    see main.c's log_lock for why that matters. */
    bus_mutex = xSemaphoreCreateMutex();
    return bus_mutex != NULL;
}

/* ---------------------------------------------------------------------------
 * Transfers
 * --------------------------------------------------------------------------- */

/* ---------------------------------------------------------------------------
 * Wait-time bookkeeping (step 3b)
 * ---------------------------------------------------------------------------
 *
 * How long each device's transfers wait for the mutex. With two sensors on
 * one bus that wait is the real cost of sharing, and with polled transfers it
 * is dominated by the ToF's ~123 ms frame read. Kept per device address
 * (each sensor is driven by one task, so per address = per task here).
 *
 * The slots are only touched while holding bus_mutex, so they need no lock
 * of their own. Resolution is the 1 ms tick: a wait under 1 ms reads as 0. */

#define WAIT_SLOTS 4u

typedef struct {
    uint16_t addr8; /* 0 = unused slot */
    i2c_wait_stats_t stats;
} wait_slot_t;

static wait_slot_t wait_slots[WAIT_SLOTS];

static void record_wait(uint16_t addr8, uint32_t waited_ms) {
    for (uint32_t i = 0; i < WAIT_SLOTS; i++) {
        wait_slot_t *slot = &wait_slots[i];
        if (slot->addr8 == 0u) {
            slot->addr8 = addr8; /* first transfer to this device */
        }
        if (slot->addr8 == addr8) {
            slot->stats.transfers++;
            if (waited_ms > 0u) {
                slot->stats.waited++;
            }
            if (waited_ms > slot->stats.max_wait_ms) {
                slot->stats.max_wait_ms = waited_ms;
            }
            return;
        }
    }
    /* More than WAIT_SLOTS devices: not counted. There are two. */
}

/* Take the mutex and note how long that took. */
static void take_bus(uint16_t addr8) {
    TickType_t start = xTaskGetTickCount();
    (void)xSemaphoreTake(bus_mutex, portMAX_DELAY);
    record_wait(addr8, (uint32_t)(xTaskGetTickCount() - start));
}

bool i2c_bus_wait_stats(uint16_t addr8, i2c_wait_stats_t *out) {
    bool found = false;
    (void)xSemaphoreTake(bus_mutex, portMAX_DELAY); /* not counted: not a transfer */
    for (uint32_t i = 0; i < WAIT_SLOTS; i++) {
        if (wait_slots[i].addr8 == addr8) {
            *out = wait_slots[i].stats;
            wait_slots[i].stats = (i2c_wait_stats_t){0}; /* start a new window */
            found = true;
            break;
        }
    }
    (void)xSemaphoreGive(bus_mutex);
    return found;
}

/* The timeout covers the WHOLE transfer (polled: the HAL's one tickstart;
 * interrupt-driven: the notification wait), so it must scale with length: ~90 us per byte at 100 kHz,
 * doubled, plus a floor for the address phase and clock stretching. */
static uint32_t timeout_ms(uint32_t len) {
    return 50u + len / 5u;
}

#ifdef I2C_POLLED

/* Step 3b: the task spins inside the HAL until the transfer ends. */
static bool transfer(bool is_write, uint16_t addr8, uint16_t reg, uint16_t reg_size,
                     uint8_t *data, uint16_t len) {
    HAL_StatusTypeDef st =
        is_write ? HAL_I2C_Mem_Write(&i2c1, addr8, reg, reg_size, data, len, timeout_ms(len))
                 : HAL_I2C_Mem_Read(&i2c1, addr8, reg, reg_size, data, len, timeout_ms(len));
    return st == HAL_OK;
}

#else

/* A transfer that never completes (a slave holding SCL low forever, a lost
 * interrupt) must not leave the task blocked and the mutex held for good.
 * After the timeout: silence the interrupts, so a late one cannot fire into
 * the next transfer, and re-initialise the peripheral, which also clears the
 * HAL's "busy" state. Init still holds the configuration from i2c_bus_init. */
static void abandon_transfer(void) {
    HAL_NVIC_DisableIRQ(I2C1_EV_IRQn);
    HAL_NVIC_DisableIRQ(I2C1_ER_IRQn);
    (void)HAL_I2C_DeInit(&i2c1);
    (void)HAL_I2C_Init(&i2c1);
    HAL_NVIC_EnableIRQ(I2C1_EV_IRQn);
    HAL_NVIC_EnableIRQ(I2C1_ER_IRQn);
}

/* Step 3c: start the transfer, then block until the ISR says it is done. */
static bool transfer(bool is_write, uint16_t addr8, uint16_t reg, uint16_t reg_size,
                     uint8_t *data, uint16_t len) {
    /* Clear a stale notification (a completion that arrived after an earlier
     * timeout), or the wait below would return at once, mid-transfer. */
    (void)ulTaskNotifyTake(pdTRUE, 0);
    transfer_ok = false;
    waiting_task = xTaskGetCurrentTaskHandle();

    HAL_StatusTypeDef st =
        is_write ? HAL_I2C_Mem_Write_IT(&i2c1, addr8, reg, reg_size, data, len)
                 : HAL_I2C_Mem_Read_IT(&i2c1, addr8, reg, reg_size, data, len);
    bool ok = false;
    if (st == HAL_OK) {
        /* If the transfer already finished, the notification is waiting and
         * this returns at once: a notification is not lost for arriving
         * before the wait, unlike a bare "event" flag. */
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(timeout_ms(len))) != 0u) {
            ok = transfer_ok;
        } else {
            abandon_transfer();
        }
    }
    waiting_task = NULL;
    return ok;
}

/* Called by the HAL inside the I2C interrupt. Wake the task; if it outranks
 * the task that was interrupted, portYIELD_FROM_ISR switches to it as soon
 * as the ISR returns, rather than at the next tick. */
static void transfer_done_from_isr(bool ok) {
    transfer_ok = ok;
    BaseType_t higher_priority_woken = pdFALSE;
    TaskHandle_t task = waiting_task;
    if (task != NULL) {
        vTaskNotifyGiveFromISR(task, &higher_priority_woken);
    }
    portYIELD_FROM_ISR(higher_priority_woken);
}

/* The HAL's completion callbacks: weak in the HAL, defined here. Only I2C1
 * is in use; check anyway, as hal_timebase_tim6.c does. */
void HAL_I2C_MemTxCpltCallback(I2C_HandleTypeDef *hi2c) {
    if (hi2c == &i2c1) {
        transfer_done_from_isr(true);
    }
}

void HAL_I2C_MemRxCpltCallback(I2C_HandleTypeDef *hi2c) {
    if (hi2c == &i2c1) {
        transfer_done_from_isr(true);
    }
}

/* NACK (no device at the address: the AMG probe at 0x68 lands here on every
 * boot), bus error, arbitration loss. The HAL has already sent a STOP. */
void HAL_I2C_ErrorCallback(I2C_HandleTypeDef *hi2c) {
    if (hi2c == &i2c1) {
        transfer_done_from_isr(false);
    }
}

void HAL_I2C_AbortCpltCallback(I2C_HandleTypeDef *hi2c) {
    if (hi2c == &i2c1) {
        transfer_done_from_isr(false);
    }
}

/* The vectors (named in the startup file, weak until defined). Each one is
 * timed with the cycle counter: this is the CPU cost of the interrupt-driven
 * design, which the kernel's per-task stats cannot see. */
void I2C1_EV_IRQHandler(void);
void I2C1_ER_IRQHandler(void);

void I2C1_EV_IRQHandler(void) {
    uint32_t start = DWT->CYCCNT;
    HAL_I2C_EV_IRQHandler(&i2c1);
    isr_cycles += DWT->CYCCNT - start;
    isr_count++;
}

void I2C1_ER_IRQHandler(void) {
    uint32_t start = DWT->CYCCNT;
    HAL_I2C_ER_IRQHandler(&i2c1);
    isr_cycles += DWT->CYCCNT - start;
    isr_count++;
}

#endif /* I2C_POLLED */

void i2c_bus_isr_stats(uint32_t *count, uint32_t *cycles) {
#ifdef I2C_POLLED
    *count = 0;
    *cycles = 0;
#else
    taskENTER_CRITICAL(); /* masks the I2C ISR (priority 6 >= 5) */
    *count = isr_count;
    *cycles = isr_cycles;
    isr_count = 0;
    isr_cycles = 0;
    taskEXIT_CRITICAL();
#endif
}

bool i2c_bus_write(uint16_t addr8, uint16_t reg, uint16_t reg_size, const uint8_t *data,
                   uint32_t len) {
    /* The HAL takes a uint16_t length. The ULD's biggest single write is the
     * 32 KB firmware chunk, which fits; refuse anything that would not, rather
     * than silently truncating it. */
    if (len > 0xFFFFu) {
        return false;
    }
    take_bus(addr8);
    /* The HAL's buffer argument is not const (it is shared with the receive
     * path); it never writes through it on a transmit. */
    bool ok = transfer(true, addr8, reg, reg_size, (uint8_t *)data, (uint16_t)len);
    (void)xSemaphoreGive(bus_mutex);
    return ok;
}

bool i2c_bus_read(uint16_t addr8, uint16_t reg, uint16_t reg_size, uint8_t *data, uint32_t len) {
    if (len > 0xFFFFu) {
        return false;
    }
    take_bus(addr8);
    bool ok = transfer(false, addr8, reg, reg_size, data, (uint16_t)len);
    (void)xSemaphoreGive(bus_mutex);
    return ok;
}
