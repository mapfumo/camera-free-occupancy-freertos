/**
 * @file host_pipeline.c
 * @brief Host tool: the A4 pipeline (encode, softmax, debounce, report rule,
 *        JSON line) on the PC, fed frames recorded from the Rust firmware.
 *
 * Driven by tests/replay_rust_log.py, which parses a coworkos fused_stream
 * log and checks this tool's output against what the Rust firmware did with
 * the same frames. The model itself cannot run here (ST ships its runtime
 * for Cortex-M only), so the logged Rust logits stand in for it; everything
 * either side of the model is the real C.
 *
 *   gcc -std=c11 -O2 -Wall -Wextra -Werror -I src tests/host_pipeline.c \
 *       src/encode.c src/debounce.c src/telemetry_format.c -lm \
 *       -o build/host_pipeline
 *
 * Input, one line per paired frame:
 *   frame t_ms d0..d63 s0..s63 h0..h63 l0 l1 l2
 * Output, one line per frame:
 *   frame x0..x191 p0 p1 p2 cls change report|- json|-
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "debounce.h"
#include "encode.h"
#include "telemetry.h"

#define RANGING_HZ 5u

int main(void) {
    debouncer_t deb;
    debounce_init(&deb);
    unsigned since_report = 0;

    for (;;) {
        unsigned frame, t_ms;
        if (scanf("%u %u", &frame, &t_ms) != 2) {
            break;
        }
        int16_t d[64], h[64];
        uint8_t s[64];
        float logits[3];
        for (int i = 0; i < 64; i++) {
            int v;
            if (scanf("%d", &v) != 1) return 2;
            d[i] = (int16_t)v;
        }
        for (int i = 0; i < 64; i++) {
            int v;
            if (scanf("%d", &v) != 1) return 2;
            s[i] = (uint8_t)v;
        }
        for (int i = 0; i < 64; i++) {
            int v;
            if (scanf("%d", &v) != 1) return 2;
            h[i] = (int16_t)v;
        }
        for (int i = 0; i < 3; i++) {
            if (scanf("%f", &logits[i]) != 1) return 2;
        }

        float x[ENCODE_INPUTS];
        encode(d, s, h, x);

        /* Same softmax as model.c (not linked here: it needs the ST headers). */
        float m = fmaxf(fmaxf(logits[0], logits[1]), logits[2]);
        float e[3] = {expf(logits[0] - m), expf(logits[1] - m), expf(logits[2] - m)};
        float sum = e[0] + e[1] + e[2];
        float p[3] = {e[0] / sum, e[1] / sum, e[2] / sum};
        int cls = 0;
        for (int i = 1; i < 3; i++) {
            if (logits[i] > logits[cls]) cls = i;
        }

        /* The inference task's report rule, verbatim. */
        since_report++;
        int report = STATE_NONE;
        int changed = 0;
        int st = debounce_update(&deb, cls);
        if (st != STATE_NONE) {
            since_report = 0;
            report = st;
            changed = 1;
        } else if (since_report >= RANGING_HZ) {
            report = debounce_state(&deb);
            since_report = 0;
        }

        printf("%u", frame);
        for (unsigned i = 0; i < ENCODE_INPUTS; i++) {
            printf(" %.9g", (double)x[i]);
        }
        printf(" %.9g %.9g %.9g %d %d", (double)p[0], (double)p[1], (double)p[2], cls, st);
        int occ = debounce_occupied(&deb);
        if (report != STATE_NONE && occ >= 0) {
            telemetry_report_t r = {frame, t_ms, (uint8_t)report, occ == 1, p[report], changed != 0};
            char line[TELEMETRY_LINE_MAX];
            size_t n = telemetry_format(&r, line);
            if (n > 0 && line[n - 1] == '\n') line[n - 1] = '\0';
            printf(" %s%s %s\n", telemetry_class_names[report], changed ? "*" : "", line);
        } else {
            printf(" - -\n");
        }
    }
    return 0;
}
