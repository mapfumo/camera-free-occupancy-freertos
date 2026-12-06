/**
 * @file i2c_bus.h
 * @brief I2C1, the sensor bus, shared by every task that talks to a sensor.
 *
 * PB8 = SCL, PB9 = SDA (the ARDUINO header's I2C pins), 100 kHz, the same as
 * coworkos's fused_stream. The VL53L5CX (0x52 in 8-bit form) and the
 * AMG8833 (0x68/0x69 in 7-bit form) both live on it.
 *
 * Every transfer takes a mutex, so two tasks can use the bus without
 * corrupting each other's transactions. The C twin of the Rust firmware's
 * `BusContext`, where the same sharing is enforced by the borrow checker and
 * a raw pointer instead.
 */

#ifndef I2C_BUS_H
#define I2C_BUS_H

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief Power the ToF sensor, clear a stuck bus, start I2C1, create the mutex.
 *
 * Must be called from a TASK (it sleeps with vTaskDelay), once, before any
 * other function here.
 *
 * @return false if the peripheral could not be set up or SDA stays stuck low.
 */
bool i2c_bus_init(void);

/**
 * @brief Write @p len bytes starting at 16-bit register @p reg.
 *
 * @param addr8 device address in 8-bit (already shifted) form: the HAL's
 *              convention and the ULD's. A 7-bit address must be `<< 1`.
 * @return true on success.
 */
bool i2c_bus_write(uint16_t addr8, uint16_t reg, uint16_t reg_size, const uint8_t *data,
                   uint32_t len);

/** @brief Read @p len bytes starting at register @p reg (see i2c_bus_write). */
bool i2c_bus_read(uint16_t addr8, uint16_t reg, uint16_t reg_size, uint8_t *data, uint32_t len);

/** Mutex waits for one device since the last i2c_bus_wait_stats() call. */
typedef struct {
    uint32_t transfers;   /**< transfers to this device */
    uint32_t waited;      /**< of those, how many found the bus busy (>= 1 ms) */
    uint32_t max_wait_ms; /**< longest wait for the mutex */
} i2c_wait_stats_t;

/**
 * @brief Copy out, then reset, the wait statistics for device @p addr8.
 *
 * Takes the bus mutex itself, so it may wait a ToF frame read (~123 ms).
 * @return false if no transfer to @p addr8 has happened yet.
 */
bool i2c_bus_wait_stats(uint16_t addr8, i2c_wait_stats_t *out);

/**
 * @brief Copy out, then reset, the I2C interrupt count and the CPU cycles
 * spent in the handlers (both 0 in the polled build).
 */
void i2c_bus_isr_stats(uint32_t *count, uint32_t *cycles);

/** Register-address widths for reg_size: the ToF uses 16-bit, the AMG 8-bit. */
#define I2C_REG_8BIT 1u
#define I2C_REG_16BIT 2u

#endif /* I2C_BUS_H */
