/**
 * @file telemetry_format.c
 * @brief The occupancy JSON line, built without printf (the project has
 *        none; see rtt.h), which also keeps newlib's formatter out of the
 *        size comparison. No hardware here, so the host tests link it too.
 */
#include "telemetry.h"

const char *const telemetry_class_names[3] = {"empty", "seated", "present"};

typedef struct {
    char *buf;
    size_t len;
    bool ok;
} line_t;

static void put_str(line_t *l, const char *s) {
    while (*s != '\0') {
        if (l->len + 1u >= TELEMETRY_LINE_MAX) { /* keep room for the NUL */
            l->ok = false;
            return;
        }
        l->buf[l->len++] = *s++;
    }
}

static void put_u32(line_t *l, uint32_t v) {
    char tmp[11];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v != 0u);
    char out[12];
    for (int i = 0; i < n; i++) {
        out[i] = tmp[n - 1 - i];
    }
    out[n] = '\0';
    put_str(l, out);
}

/* "{:.3}" for 0..1: 0.9734 -> "0.973", 1.0 -> "1.000". Rounds half up on
 * the scaled value; Rust rounds the exact decimal expansion, so a value
 * sitting exactly on a half-thousandth could differ in the last digit.
 * Probabilities from a softmax essentially never land there. */
static void put_fixed3(line_t *l, float v) {
    if (v < 0.0f) {
        put_str(l, "-");
        v = -v;
    }
    uint32_t milli = (uint32_t)(v * 1000.0f + 0.5f);
    put_u32(l, milli / 1000u);
    put_str(l, ".");
    uint32_t frac = milli % 1000u;
    if (frac < 100u) {
        put_str(l, "0");
    }
    if (frac < 10u) {
        put_str(l, "0");
    }
    put_u32(l, frac);
}

size_t telemetry_format(const telemetry_report_t *r, char buf[TELEMETRY_LINE_MAX]) {
    line_t l = {buf, 0u, true};
    uint8_t st = r->state < 3u ? r->state : 0u;
    put_str(&l, "{\"frame\":");
    put_u32(&l, r->frame);
    put_str(&l, ",\"uptime_ms\":");
    put_u32(&l, r->uptime_ms);
    put_str(&l, ",\"state\":\"");
    put_str(&l, telemetry_class_names[st]);
    put_str(&l, "\",\"state_id\":");
    put_u32(&l, st);
    put_str(&l, ",\"occupied\":");
    put_str(&l, r->occupied ? "true" : "false");
    put_str(&l, ",\"confidence\":");
    put_fixed3(&l, r->confidence);
    put_str(&l, ",\"changed\":");
    put_str(&l, r->changed ? "true" : "false");
    put_str(&l, "}\n");
    if (!l.ok) {
        buf[0] = '\0';
        return 0u;
    }
    buf[l.len] = '\0';
    return l.len;
}
