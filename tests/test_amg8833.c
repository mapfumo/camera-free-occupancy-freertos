/**
 * @file test_amg8833.c
 * @brief Host test for the AMG8833 conversions: runs on the PC, not the board.
 *
 *   gcc -std=c11 -Wall -Wextra -Werror -I src tests/test_amg8833.c -o build/test_amg8833 \
 *       && build/test_amg8833
 *
 * The same cases as the (unrunnable) tests in coworkos amg8833.rs, put
 * through the composed conversion the driver actually uses. The overflow
 * case was a real bug in the Rust version: 2047 x 25 does not fit int16_t.
 */

#include <stdint.h>
#include <stdio.h>

#include "amg8833.h"

static int failures;

static void check(const char *what, int got, int want) {
    if (got != want) {
        printf("FAIL %-40s got %d, want %d\n", what, got, want);
        failures++;
    }
}

int main(void) {
    /* Pixels: 12-bit two's complement, 0.25 C per LSB. */
    check("pixel 0", amg8833_pixel_to_centi(0x0000), 0);
    check("pixel 25.00 C (100 LSB)", amg8833_pixel_to_centi(0x0064), 2500);
    check("pixel 80 C, top of spec (320)", amg8833_pixel_to_centi(0x0140), 8000);
    check("pixel -1 LSB sign-extends", amg8833_pixel_to_centi(0x0FFF), -25);
    check("pixel -50 C (-200)", amg8833_pixel_to_centi(0x0F38), -5000);
    check("pixel bits above 12 ignored", amg8833_pixel_to_centi(0xF064), 2500);
    check("pixel 2047 saturates high", amg8833_pixel_to_centi(0x07FF), INT16_MAX);
    check("pixel -2048 saturates low", amg8833_pixel_to_centi(0x0800), INT16_MIN);

    /* Thermistor: sign-and-magnitude, 0.0625 C per LSB. */
    check("thermistor 0", amg8833_thermistor_to_centi(0x0000), 0);
    check("thermistor 25.00 C (400)", amg8833_thermistor_to_centi(0x0190), 2500);
    check("thermistor 29.9375 C (479)", amg8833_thermistor_to_centi(0x01DF), 2993);
    check("thermistor -0.0625 C is a flag", amg8833_thermistor_to_centi(0x0801), -6);
    check("thermistor -25.00 C", amg8833_thermistor_to_centi(0x0990), -2500);

    if (failures == 0) {
        printf("test_amg8833: all 13 checks passed\n");
        return 0;
    }
    return 1;
}
