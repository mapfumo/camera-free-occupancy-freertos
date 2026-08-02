/**
 * @file rtt.h
 * @brief Minimal RTT (Real-Time Transfer) output — printing without a UART.
 *
 * On the Rust side of this project, `defmt` over RTT gives us logging. This is
 * the C equivalent, written from scratch rather than dropped in.
 *
 * Two reasons for writing it:
 *
 * 1. **Licence.** SEGGER's reference RTT implementation is licensed for use
 *    with SEGGER J-Link probes. This board has an on-board ST-LINK, and we
 *    talk to it with probe-rs. Rather than argue about whether that is within
 *    the terms, this is an independent implementation of the same wire format.
 *
 * 2. **It is the point.** The satellite exists to learn what the vendor layers
 *    hide. RTT is about eighty lines of ring buffer; understanding it is
 *    cheaper than trusting it.
 *
 * ## How RTT works
 *
 * There is no protocol on a wire. The target puts a **control block** in RAM
 * containing the magic string `"SEGGER RTT"`, a ring buffer, and two offsets:
 *
 * - `WrOff` — where the target will write next. Only the target changes it.
 * - `RdOff` — how far the host has read. Only the host changes it.
 *
 * The debug probe can read and write the target's memory *while the CPU is
 * running*, over the same SWD wires used to flash it. So the host finds the
 * control block by scanning RAM for the magic string, then repeatedly reads
 * the buffer between the two offsets and advances `RdOff`.
 *
 * Because each side owns exactly one offset, no locking is needed between
 * target and host. That single design decision is what makes RTT fast: writing
 * a log line costs a memcpy, with no peripheral and no waiting.
 */

#ifndef RTT_H
#define RTT_H

#include <stddef.h>

/**
 * @brief Initialise the control block. Call once, before any output.
 *
 * Must run before the first `rtt_write`. Safe to call with no debugger
 * attached — output is simply discarded.
 */
void rtt_init(void);

/**
 * @brief Write raw bytes to the host.
 *
 * Non-blocking: if the buffer is full because nothing is draining it, the
 * write is **dropped**. That is deliberate. The alternative — blocking until
 * the host catches up — means firmware that runs correctly on the bench and
 * hangs the moment it is unplugged from the debugger, which is a far worse
 * failure than a missing log line.
 */
void rtt_write(const void *data, size_t length);

/** @brief Write a NUL-terminated string. */
void rtt_print(const char *string);

/**
 * @brief Write a string followed by CRLF.
 */
void rtt_println(const char *string);

/**
 * @brief Write a signed decimal integer.
 *
 * There is no `printf` here on purpose. Pulling in newlib's formatted output
 * costs several kilobytes of flash and drags in a heap; on a part where we are
 * about to be counting RAM for FreeRTOS task stacks, that is a poor trade for
 * a bring-up log.
 */
void rtt_print_int(int value);

/** @brief Write an unsigned value as `0x` followed by 8 hex digits. */
void rtt_print_hex(unsigned int value);

#endif /* RTT_H */
