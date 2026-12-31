/**
 * @file debounce.c
 * @brief See debounce.h. Line-for-line with debounce.rs, including the
 *        saturating counters, so long runs behave the same.
 */
#include "debounce.h"

static uint8_t sat_inc_u8(uint8_t v) {
    return v == UINT8_MAX ? v : (uint8_t)(v + 1u);
}

static uint16_t sat_inc_u16(uint16_t v) {
    return v == UINT16_MAX ? v : (uint16_t)(v + 1u);
}

void debounce_init(debouncer_t *d) {
    d->occupied = -1;
    d->occ_candidate = false;
    d->occ_run = 0;
    d->cls = STATE_NONE;
    d->class_candidate = -1; /* Rust: usize::MAX, "no candidate" */
    d->class_run = 0;
    d->seated = 0;
    d->present = 0;
    d->reported = STATE_NONE;
}

int debounce_update(debouncer_t *d, int cls) {
    bool occ = cls != STATE_EMPTY;

    if (occ == d->occ_candidate) {
        d->occ_run = sat_inc_u8(d->occ_run);
    } else {
        d->occ_candidate = occ;
        d->occ_run = 1;
    }
    if (d->occ_run >= DEBOUNCE_FRAMES_TO_CHANGE && d->occupied != (int8_t)occ) {
        d->occupied = (int8_t)occ;
    }

    /* Not (yet) occupied and this frame says empty: forget the class. */
    if (d->occupied != 1 && !occ) {
        d->cls = STATE_NONE;
        d->class_candidate = -1;
        d->class_run = 0;
        d->seated = 0;
        d->present = 0;
    }

    if (occ) {
        if (cls == STATE_SEATED) {
            d->seated = sat_inc_u16(d->seated);
        } else {
            d->present = sat_inc_u16(d->present);
        }
        if (cls == d->class_candidate) {
            d->class_run = sat_inc_u8(d->class_run);
        } else {
            d->class_candidate = (int8_t)cls;
            d->class_run = 1;
        }
        if (d->class_run >= DEBOUNCE_FRAMES_TO_CHANGE) {
            d->cls = (int8_t)cls;
        }
    }

    int now;
    if (d->occupied < 0) {
        return STATE_NONE;
    } else if (d->occupied == 0) {
        now = STATE_EMPTY;
    } else if (d->cls != STATE_NONE) {
        now = d->cls;
    } else {
        now = d->seated > d->present ? STATE_SEATED : STATE_PRESENT;
    }

    if (d->reported == now) {
        return STATE_NONE;
    }
    d->reported = (int8_t)now;
    return now;
}
