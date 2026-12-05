/**
 * @file amg8833.h
 * @brief Panasonic AMG8833 "Grid-EYE" 8x8 thermopile array, on i2c_bus.
 *
 * The C twin of coworkos `firmware/src/amg8833.rs`. Same registers, same
 * units, same datasheet reading of the two number formats. The Rust driver
 * takes the bus as an argument on every call; here the bus is the global
 * i2c_bus module (with its mutex), so the driver only needs the address.
 *
 * ## Units
 *
 * Everything comes out in **centidegrees Celsius** (int16_t): 2537 is
 * 25.37 C. Integers for the same reason as the Rust: one exact
 * representation in logs, CSVs and model input.
 *
 * ## Two number formats (the easy thing to get wrong)
 *
 *   pixels      12-bit two's complement,    0.25 C per LSB
 *   thermistor  12-bit sign-and-magnitude,  0.0625 C per LSB
 *
 * The two conversions are `static inline` below, not hidden in the .c file,
 * so tests/test_amg8833.c can compile and check them on the PC without any
 * of the embedded code. (The Rust tests cannot run: the crate only builds for
 * the Cortex-M target. Here the maths is reachable on its own.)
 */

#ifndef AMG8833_H
#define AMG8833_H

#include <stdbool.h>
#include <stdint.h>

#define AMG8833_PIXELS 64u

/** 7-bit addresses: AD_SELECT low (part default) and high (this rig's
 * SparkFun breakout). The HAL wants them shifted: 0xD0 and 0xD2. */
#define AMG8833_ADDR7_DEFAULT 0x68u
#define AMG8833_ADDR7_ALT 0x69u

/**
 * @brief Find the sensor at either address.
 *
 * @param[out] addr8 the address that answered, in the HAL's 8-bit form.
 * @return false if neither address ACKs.
 */
bool amg8833_probe(uint16_t *addr8);

/**
 * @brief Wake, reset to power-on state, interrupts off, 10 frames/s.
 *
 * The reset is deliberate (see the Rust driver): after a debugger reflash
 * the sensor keeps whatever the previous firmware configured.
 */
bool amg8833_init(uint16_t addr8);

/**
 * @brief Read all 64 pixels, centidegrees, index row * 8 + col.
 *
 * Raw order is already this rig's world frame (orientation re-established
 * 2026-11-22, see amg8833.rs ORIENTATION), so no remapping is done.
 * One 128-byte transaction, ~12 ms at 100 kHz.
 */
bool amg8833_read_frame(uint16_t addr8, int16_t out[AMG8833_PIXELS]);

/** @brief The sensor's own die temperature, centidegrees. */
bool amg8833_read_thermistor(uint16_t addr8, int16_t *centi);

/* ---------------------------------------------------------------------------
 * Conversions (pure; host-testable)
 * --------------------------------------------------------------------------- */

/**
 * @brief One pixel word (low byte first on the wire) to centidegrees.
 *
 * Sign-extend the 12-bit value, then x25 (0.25 C = 25 centidegrees).
 * Saturates rather than wrapping: 2047 x 25 = 51175 does not fit int16_t,
 * and a wrap would turn a garbled read into a plausible sub-zero reading.
 * The clamp never touches the sensor's real -20..80 C range.
 */
static inline int16_t amg8833_pixel_to_centi(uint16_t word) {
    int32_t value = (int32_t)(word & 0x0FFFu);
    if ((value & 0x0800) != 0) {
        value -= 0x1000; /* sign-extend: 0xFFF -> -1, 0x800 -> -2048 */
    }
    int32_t centi = value * 25;
    if (centi > INT16_MAX) {
        centi = INT16_MAX;
    } else if (centi < INT16_MIN) {
        centi = INT16_MIN;
    }
    return (int16_t)centi;
}

/**
 * @brief Thermistor word to centidegrees.
 *
 * Bit 11 is a sign FLAG, bits 10..0 the magnitude, 0.0625 C per LSB, so
 * x625 / 100. In int32 so the multiply cannot overflow before the divide
 * (2047 x 625 = 1,279,375). Truncates toward zero, as the Rust does.
 */
static inline int16_t amg8833_thermistor_to_centi(uint16_t word) {
    int32_t magnitude = (int32_t)(word & 0x07FFu);
    int32_t signed_value = ((word & 0x0800u) != 0u) ? -magnitude : magnitude;
    return (int16_t)((signed_value * 625) / 100);
}

#endif /* AMG8833_H */
