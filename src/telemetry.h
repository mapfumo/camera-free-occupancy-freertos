/**
 * @file telemetry.h
 * @brief The occupancy JSON line, on USART1 (PA9, the ST-LINK virtual COM port).
 *
 * Same contract as coworkos `firmware/src/telemetry.rs`, byte for byte, so
 * the existing serial-to-MQTT bridge cannot tell which firmware sent it:
 *
 *   {"frame":1234,"uptime_ms":248110,"state":"seated","state_id":1,
 *    "occupied":true,"confidence":0.973,"changed":false}\n
 */
#ifndef TELEMETRY_H
#define TELEMETRY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TELEMETRY_LINE_MAX 192u
#define TELEMETRY_BAUD 115200u

typedef struct {
    uint32_t frame;
    uint32_t uptime_ms;
    uint8_t state; /* 0 empty, 1 seated, 2 present */
    bool occupied;
    float confidence; /* model probability of the reported state */
    bool changed;
} telemetry_report_t;

extern const char *const telemetry_class_names[3];

/** Formats one line, newline included. Returns its length (0 if it did not fit). */
size_t telemetry_format(const telemetry_report_t *r, char buf[TELEMETRY_LINE_MAX]);

/** USART1 TX on PA9 at 115200 8N1. Returns false if the HAL refused. */
bool telemetry_uart_init(void);

/** Blocking write of one line. Call from the telemetry task only. */
bool telemetry_uart_write(const char *line, size_t len);

#endif /* TELEMETRY_H */
