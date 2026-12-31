/**
 * @file encode.h
 * @brief One paired ToF + thermal frame -> the model's 3x8x8 input.
 *
 * A port of coworkos `firmware/src/encode.rs` and the ToF orientation in
 * `vl53l5cx/mod.rs`. Both must stay identical to the Rust versions, or this
 * firmware runs the same network on different inputs and the comparison
 * means nothing. tests/test_encode.c pins the cases down on the host.
 */
#ifndef ENCODE_H
#define ENCODE_H

#include <stdint.h>

#define ENCODE_SIDE 8u
#define ENCODE_ZONES 64u
#define ENCODE_INPUTS (3u * ENCODE_ZONES)

/* Distances are clipped here and scaled to 0..1 (as training). */
#define ENCODE_D_MAX_MM 2000.0f

/* ULD target_status values that mean "trust this distance". */
#define ENCODE_STATUS_VALID 5u
#define ENCODE_STATUS_VALID_WEAK 9u

/**
 * Reorder a raw ULD grid into the world frame the model was trained on.
 * On this mount that is a column flip (coworkos vl53l5cx::ORIENTATION:
 * no transpose, no row flip, flip columns). Distance and status must go
 * through the same reorder, or a zone gets judged by its neighbour's status.
 */
void encode_tof_to_world_i16(const int16_t raw[ENCODE_ZONES], int16_t world[ENCODE_ZONES]);
void encode_tof_to_world_u8(const uint8_t raw[ENCODE_ZONES], uint8_t world[ENCODE_ZONES]);

/**
 * Channels, each 64 floats in row-major world order:
 *   0  valid mask: 1 where the status is valid and the distance > 0
 *   1  distance:   min(d, 2000) / 2000 where valid, else 1.0 ("far")
 *   2  thermal:    pixel C minus the frame's median C (thermal excess)
 * The AMG8833 is already in world order (coworkos amg8833::ORIENTATION is
 * the identity), so thermal goes in as read. thermal is in centi-degrees.
 */
void encode(const int16_t distance[ENCODE_ZONES], const uint8_t status[ENCODE_ZONES],
            const int16_t thermal[ENCODE_ZONES], float out[ENCODE_INPUTS]);

#endif /* ENCODE_H */
