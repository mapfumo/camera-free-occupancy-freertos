/**
 * @file model.c
 * @brief See model.h.
 *
 * The network's context and activations are statics, 8-byte aligned as the
 * generated header asks, so they show up in the link map (where RAM is
 * counted for the comparison) rather than on a task stack. Only the
 * inference task calls model_run, so nothing here needs a lock.
 */
#include "model.h"

#include <math.h>
#include <string.h>

#include "stm32u5xx_hal.h"

#include "occupancy.h"

static _stai_occupancy_context context __attribute__((aligned(STAI_OCCUPANCY_CONTEXT_ALIGNMENT)));
static uint8_t activations[STAI_OCCUPANCY_ACTIVATIONS_SIZE_BYTES] __attribute__((aligned(8)));

static stai_network *net;
static float *input;
static const float *output;

uint32_t model_init(void) {
    /* The ST runtime refuses to run on a part whose CRC unit it cannot use. */
    __HAL_RCC_CRC_CLK_ENABLE();

    net = (stai_network *)&context;
    stai_return_code rc = stai_runtime_init();
    if (rc == STAI_SUCCESS) {
        rc = stai_occupancy_init(net);
    }
    if (rc == STAI_SUCCESS) {
        const stai_ptr act = activations;
        rc = stai_occupancy_set_activations(net, &act, 1);
    }
    stai_ptr in_ptr = NULL;
    stai_ptr out_ptr = NULL;
    stai_size n = 0;
    if (rc == STAI_SUCCESS) {
        rc = stai_occupancy_get_inputs(net, &in_ptr, &n);
    }
    if (rc == STAI_SUCCESS) {
        rc = stai_occupancy_get_outputs(net, &out_ptr, &n);
    }
    if (rc != STAI_SUCCESS) {
        return (uint32_t)rc;
    }
    input = (float *)in_ptr;
    output = (const float *)out_ptr;
    return 0u;
}

uint32_t model_run(const float x[ENCODE_INPUTS], model_prediction_t *out) {
    memcpy(input, x, ENCODE_INPUTS * sizeof(float));
    stai_return_code rc = stai_occupancy_run(net, STAI_MODE_SYNC);
    if (rc != STAI_SUCCESS) {
        return (uint32_t)rc;
    }
    memcpy(out->logits, output, sizeof(out->logits));
    out->cls = 0;
    for (int i = 1; i < (int)MODEL_CLASSES; i++) {
        if (out->logits[i] > out->logits[out->cls]) {
            out->cls = i;
        }
    }
    return 0u;
}

void model_probabilities(const model_prediction_t *p, float prob[MODEL_CLASSES]) {
    float m = fmaxf(fmaxf(p->logits[0], p->logits[1]), p->logits[2]);
    float e[MODEL_CLASSES];
    float s = 0.0f;
    for (uint32_t i = 0; i < MODEL_CLASSES; i++) {
        e[i] = expf(p->logits[i] - m);
    }
    s = e[0] + e[1] + e[2]; /* same summation order as the Rust version */
    for (uint32_t i = 0; i < MODEL_CLASSES; i++) {
        prob[i] = e[i] / s;
    }
}
