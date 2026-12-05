/**
 * @file vl53l5cx_platform.c
 * @brief The seven functions ST's VL53L5CX driver (ULD) needs from us.
 *
 * The ULD is portable C: it knows the sensor's registers and firmware, and
 * nothing about this board. Whatever it needs from the platform (move bytes
 * over I2C, wait) it calls through these functions, declared in
 * vendor/vl53l5cx/platform/platform.h.
 *
 * Compare coworkos firmware `src/vl53l5cx/platform.rs`: the same seven, as
 * `extern "C"` Rust functions behind `#[no_mangle]`. In Rust each one has to
 * re-derive a safe I2C handle from the C struct's `void *ctx` (unsafe, and
 * the comments there explain why it is still sound). Here there is no such
 * step: C hands the struct over and we use it.
 *
 * Address convention: the ULD stores the sensor's address as 0x52, the 8-bit
 * (shifted) form. The Rust platform shifts it right to get Embassy's 7-bit
 * 0x29. The HAL also wants the 8-bit form, so here it passes straight through.
 */

#include <string.h>

#include "platform.h"

#include "FreeRTOS.h"
#include "task.h"

#include "i2c_bus.h"

/* The ULD treats any non-zero return as an error; 255 is its convention. */
#define STATUS_OK 0u
#define STATUS_ERROR 255u

uint8_t VL53L5CX_RdByte(VL53L5CX_Platform *p_platform, uint16_t RegisterAdress, uint8_t *p_value) {
    return i2c_bus_read(p_platform->address, RegisterAdress, I2C_REG_16BIT, p_value, 1u)
               ? STATUS_OK
               : STATUS_ERROR;
}

uint8_t VL53L5CX_WrByte(VL53L5CX_Platform *p_platform, uint16_t RegisterAdress, uint8_t value) {
    return i2c_bus_write(p_platform->address, RegisterAdress, I2C_REG_16BIT, &value, 1u)
               ? STATUS_OK
               : STATUS_ERROR;
}

uint8_t VL53L5CX_RdMulti(VL53L5CX_Platform *p_platform, uint16_t RegisterAdress, uint8_t *p_values,
                         uint32_t size) {
    return i2c_bus_read(p_platform->address, RegisterAdress, I2C_REG_16BIT, p_values, size)
               ? STATUS_OK
               : STATUS_ERROR;
}

/* No chunking needed, unlike the Rust version (256-byte pieces, because its
 * write needs the register address and data in one buffer): the HAL's
 * Mem_Write sends the register address itself, then streams the data, and
 * splits anything over 255 bytes into reloads in hardware. */
uint8_t VL53L5CX_WrMulti(VL53L5CX_Platform *p_platform, uint16_t RegisterAdress, uint8_t *p_values,
                         uint32_t size) {
    return i2c_bus_write(p_platform->address, RegisterAdress, I2C_REG_16BIT, p_values, size)
               ? STATUS_OK
               : STATUS_ERROR;
}

/* Would pulse the sensor's LPn / I2C_RST lines. Neither is wired on this rig
 * (left to the carrier's resistors, per CLAUDE.md), and the ULD never calls
 * this itself. */
uint8_t VL53L5CX_Reset_Sensor(VL53L5CX_Platform *p_platform) {
    (void)p_platform;
    return STATUS_OK;
}

/* The sensor sends 32-bit values big-endian; this core is little-endian.
 * The ULD calls this on every buffer it reads, to swap each 4-byte group in
 * place. ST's reference implementation, unchanged. */
void VL53L5CX_SwapBuffer(uint8_t *buffer, uint16_t size) {
    for (uint32_t i = 0; i + 3u < size; i += 4u) {
        uint32_t tmp = ((uint32_t)buffer[i] << 24) | ((uint32_t)buffer[i + 1u] << 16) |
                       ((uint32_t)buffer[i + 2u] << 8) | (uint32_t)buffer[i + 3u];
        memcpy(&buffer[i], &tmp, 4u);
    }
}

/* The difference from a bare-metal port: the ULD's waits (up to hundreds of
 * ms during init) become vTaskDelay, so the CPU goes to other tasks while the
 * sensor boots. Consequence: every ULD call must come from a task, never
 * from main() before the scheduler starts, where vTaskDelay is not allowed.
 * The Rust version blocks (`block_for`) here; the async executor gets
 * nothing back during the wait. */
uint8_t VL53L5CX_WaitMs(VL53L5CX_Platform *p_platform, uint32_t TimeMs) {
    (void)p_platform;
    vTaskDelay(pdMS_TO_TICKS(TimeMs));
    return STATUS_OK;
}
