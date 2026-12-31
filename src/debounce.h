/**
 * @file debounce.h
 * @brief The two debouncers, ported from coworkos `firmware/src/debounce.rs`.
 *
 * Occupancy (empty vs anything else) changes after 8 frames in a row; the
 * seated/present class changes after 8 frames in a row of the new class.
 * Until the class has held once, the majority since occupancy began decides.
 * Behaviour must match the Rust version frame for frame:
 * tests/test_debounce.c replays a recorded fused_stream log against it.
 */
#ifndef DEBOUNCE_H
#define DEBOUNCE_H

#include <stdbool.h>
#include <stdint.h>

#define DEBOUNCE_FRAMES_TO_CHANGE 8u

#define STATE_EMPTY 0
#define STATE_SEATED 1
#define STATE_PRESENT 2
#define STATE_NONE (-1) /* Rust's None: nothing has held yet */

typedef struct {
    int8_t occupied; /* -1 none, 0 false, 1 true */
    bool occ_candidate;
    uint8_t occ_run;
    int8_t cls; /* STATE_NONE or a class */
    int8_t class_candidate;
    uint8_t class_run;
    uint16_t seated;
    uint16_t present;
    int8_t reported; /* STATE_NONE or a state */
} debouncer_t;

void debounce_init(debouncer_t *d);

/** Feed one raw class (0..2). Returns the new state if it changed, else STATE_NONE. */
int debounce_update(debouncer_t *d, int cls);

/** The current reported state, or STATE_NONE until occupancy has first held. */
static inline int debounce_state(const debouncer_t *d) {
    return d->reported;
}

/** Debounced occupancy: -1 none yet, 0 vacant, 1 occupied. */
static inline int debounce_occupied(const debouncer_t *d) {
    return d->occupied;
}

#endif /* DEBOUNCE_H */
