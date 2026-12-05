/**
 * @file i2c_bus.c
 * @brief I2C1 through the HAL, guarded by a FreeRTOS mutex.
 *
 * Compare coworkos firmware: `src/i2c_recovery.rs` (recovery),
 * `src/vl53l5cx/platform.rs` (transfers), and the start of
 * `src/bin/fused_stream.rs` (power and bus set-up). Same steps, same order.
 *
 * ## Blocking transfers, for now
 *
 * HAL_I2C_Mem_Read/Write here POLL: the calling task spins on status flags
 * until the transfer ends. Under FreeRTOS that is legal, but the CPU stays
 * busy, so lower-priority tasks get nothing for the transfer's length. A
 * 64-zone ToF frame is about 1.4 KB, so roughly 130 ms at 100 kHz (9 bits
 * per byte at 10 us per bit). The firmware download at start-up is ~84 KB,
 * several seconds of spinning. Step 3c replaces this with interrupt-driven
 * transfers that BLOCK the task (zero CPU) until a task notification from
 * the I2C interrupt says the transfer is done.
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

/* The HAL's timeout covers the WHOLE transfer (one tickstart, compared on
 * every flag wait), so it must scale with length: ~90 us per byte at 100 kHz,
 * doubled, plus a floor for the address phase and clock stretching. */
static uint32_t timeout_ms(uint32_t len) {
    return 50u + len / 5u;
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
    HAL_StatusTypeDef st = HAL_I2C_Mem_Write(&i2c1, addr8, reg, reg_size, (uint8_t *)data,
                                             (uint16_t)len, timeout_ms(len));
    (void)xSemaphoreGive(bus_mutex);
    return st == HAL_OK;
}

bool i2c_bus_read(uint16_t addr8, uint16_t reg, uint16_t reg_size, uint8_t *data, uint32_t len) {
    if (len > 0xFFFFu) {
        return false;
    }
    take_bus(addr8);
    HAL_StatusTypeDef st =
        HAL_I2C_Mem_Read(&i2c1, addr8, reg, reg_size, data, (uint16_t)len, timeout_ms(len));
    (void)xSemaphoreGive(bus_mutex);
    return st == HAL_OK;
}
