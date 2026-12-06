/**
 * @file runtime_stats.h
 * @brief The 1 MHz counter behind FreeRTOS run-time stats (see the .c file).
 *
 * Plain C with no HAL types, because FreeRTOSConfig.h declares these for the
 * kernel's own files.
 */

#ifndef RUNTIME_STATS_H
#define RUNTIME_STATS_H

#include <stdint.h>

/** Start TIM2 at 1 MHz and the DWT cycle counter. The kernel calls this from
 * vTaskStartScheduler (portCONFIGURE_TIMER_FOR_RUN_TIME_STATS). */
void runtime_stats_timer_init(void);

/** Microseconds since runtime_stats_timer_init, wrapping at 2^32. */
uint32_t runtime_stats_now(void);

#endif /* RUNTIME_STATS_H */
