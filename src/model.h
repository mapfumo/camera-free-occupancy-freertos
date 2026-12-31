/**
 * @file model.h
 * @brief The occupancy CNN (vendor/ai_model, ST Edge AI) behind two calls.
 *
 * Mirrors coworkos `firmware/src/inference/mod.rs`: static context and
 * activations, CRC clock on (the ST runtime checks it), copy the input in,
 * run synchronously, copy three logits out.
 */
#ifndef MODEL_H
#define MODEL_H

#include <stdbool.h>
#include <stdint.h>

#include "encode.h"

#define MODEL_CLASSES 3u

typedef struct {
    float logits[MODEL_CLASSES];
    int cls; /* argmax of the logits */
} model_prediction_t;

/** Returns 0 on success, else the stai_return_code that failed. */
uint32_t model_init(void);

/** Returns 0 on success, else the stai_return_code. */
uint32_t model_run(const float x[ENCODE_INPUTS], model_prediction_t *out);

/** Softmax of the logits (max-subtracted, as the Rust version). */
void model_probabilities(const model_prediction_t *p, float prob[MODEL_CLASSES]);

#endif /* MODEL_H */
