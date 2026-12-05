/**
 * @file amg8833.c
 * @brief AMG8833 driver: four register writes, two reads, all via i2c_bus.
 *
 * Every function is one or a few i2c_bus calls, so every function takes the
 * bus mutex and may wait for it: the ToF holds the bus ~123 ms per frame
 * while transfers are polled (until step 3c). Call from a task only.
 */

#include "amg8833.h"

#include "i2c_bus.h"

/* Register map (datasheet, "Register map"). */
#define REG_POWER_CONTROL 0x00u
#define REG_RESET 0x01u
#define REG_FRAME_RATE 0x02u
#define REG_INT_CONTROL 0x03u
#define REG_THERMISTOR_LOW 0x0Eu
#define REG_PIXEL_BASE 0x80u /* 64 x 2 bytes, low byte first, auto-increment */

#define POWER_NORMAL 0x00u
#define RESET_INITIAL 0x3Fu /* full reset; 0x30 would only clear flags */
#define INT_DISABLED 0x00u
#define FRAME_RATE_10FPS 0x00u

static bool write_reg(uint16_t addr8, uint8_t reg, uint8_t value) {
    return i2c_bus_write(addr8, reg, I2C_REG_8BIT, &value, 1u);
}

bool amg8833_probe(uint16_t *addr8) {
    static const uint8_t candidates[2] = {AMG8833_ADDR7_DEFAULT, AMG8833_ADDR7_ALT};
    for (uint32_t i = 0; i < 2u; i++) {
        uint16_t a = (uint16_t)(candidates[i] << 1);
        uint8_t power = 0;
        /* Any register read proves an ACK; power control is harmless. */
        if (i2c_bus_read(a, REG_POWER_CONTROL, I2C_REG_8BIT, &power, 1u)) {
            *addr8 = a;
            return true;
        }
    }
    return false;
}

bool amg8833_init(uint16_t addr8) {
    return write_reg(addr8, REG_POWER_CONTROL, POWER_NORMAL) &&
           write_reg(addr8, REG_RESET, RESET_INITIAL) &&
           write_reg(addr8, REG_INT_CONTROL, INT_DISABLED) &&
           write_reg(addr8, REG_FRAME_RATE, FRAME_RATE_10FPS);
}

bool amg8833_read_frame(uint16_t addr8, int16_t out[AMG8833_PIXELS]) {
    uint8_t raw[AMG8833_PIXELS * 2u];
    if (!i2c_bus_read(addr8, REG_PIXEL_BASE, I2C_REG_8BIT, raw, sizeof raw)) {
        return false;
    }
    for (uint32_t i = 0; i < AMG8833_PIXELS; i++) {
        uint16_t word = (uint16_t)(raw[2u * i] | ((uint16_t)raw[2u * i + 1u] << 8));
        out[i] = amg8833_pixel_to_centi(word);
    }
    return true;
}

bool amg8833_read_thermistor(uint16_t addr8, int16_t *centi) {
    uint8_t raw[2];
    if (!i2c_bus_read(addr8, REG_THERMISTOR_LOW, I2C_REG_8BIT, raw, sizeof raw)) {
        return false;
    }
    *centi = amg8833_thermistor_to_centi((uint16_t)(raw[0] | ((uint16_t)raw[1] << 8)));
    return true;
}
