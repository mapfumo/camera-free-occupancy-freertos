/**
 * @file encode.c
 * @brief See encode.h. Operation order follows encode.rs exactly, so the
 *        floats come out bit-for-bit the same.
 */
#include "encode.h"

#include <stdbool.h>
#include <string.h>

/* World cell (row, col) comes from raw cell (row, 7 - col). */
static uint32_t source_index(uint32_t row, uint32_t col) {
    return row * ENCODE_SIDE + (ENCODE_SIDE - 1u - col);
}

void encode_tof_to_world_i16(const int16_t raw[ENCODE_ZONES], int16_t world[ENCODE_ZONES]) {
    for (uint32_t r = 0; r < ENCODE_SIDE; r++) {
        for (uint32_t c = 0; c < ENCODE_SIDE; c++) {
            world[r * ENCODE_SIDE + c] = raw[source_index(r, c)];
        }
    }
}

void encode_tof_to_world_u8(const uint8_t raw[ENCODE_ZONES], uint8_t world[ENCODE_ZONES]) {
    for (uint32_t r = 0; r < ENCODE_SIDE; r++) {
        for (uint32_t c = 0; c < ENCODE_SIDE; c++) {
            world[r * ENCODE_SIDE + c] = raw[source_index(r, c)];
        }
    }
}

/* Insertion sort: 64 values, once per frame. Any correct sort gives the
 * same two middle values, which is all the median needs. */
static void sort_i16(int16_t *v, uint32_t n) {
    for (uint32_t i = 1; i < n; i++) {
        int16_t x = v[i];
        uint32_t j = i;
        while (j > 0u && v[j - 1u] > x) {
            v[j] = v[j - 1u];
            j--;
        }
        v[j] = x;
    }
}

void encode(const int16_t distance[ENCODE_ZONES], const uint8_t status[ENCODE_ZONES],
            const int16_t thermal[ENCODE_ZONES], float out[ENCODE_INPUTS]) {
    for (uint32_t z = 0; z < ENCODE_ZONES; z++) {
        int16_t d = distance[z];
        bool valid = (status[z] == ENCODE_STATUS_VALID || status[z] == ENCODE_STATUS_VALID_WEAK) &&
                     d > 0;
        out[z] = valid ? 1.0f : 0.0f;
        if (valid) {
            float df = (float)d;
            if (df > ENCODE_D_MAX_MM) {
                df = ENCODE_D_MAX_MM;
            }
            out[ENCODE_ZONES + z] = df / ENCODE_D_MAX_MM;
        } else {
            out[ENCODE_ZONES + z] = 1.0f;
        }
    }

    int16_t sorted[ENCODE_ZONES];
    memcpy(sorted, thermal, sizeof(sorted));
    sort_i16(sorted, ENCODE_ZONES);
    float median_c =
        ((float)sorted[ENCODE_ZONES / 2u - 1u] + (float)sorted[ENCODE_ZONES / 2u]) / 200.0f;
    for (uint32_t z = 0; z < ENCODE_ZONES; z++) {
        out[2u * ENCODE_ZONES + z] = (float)thermal[z] / 100.0f - median_c;
    }
}
