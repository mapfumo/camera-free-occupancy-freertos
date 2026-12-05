/**
 * @file clock.h
 * @brief Clock tree and instruction cache: the C twin of coworkos's
 *        `firmware/src/clock.rs`.
 *
 * Both implementations must run the core at the same speed with the same cache
 * setting, or the Gate 6 comparison measures the clock rather than the code.
 */

#ifndef CLOCK_H
#define CLOCK_H

/**
 * @brief 160 MHz SYSCLK from HSI16 through PLL1_R, all buses undivided.
 *
 * Call once, straight after HAL_Init(). On failure it never returns (there is
 * no sensible way to carry on at an unknown clock speed).
 */
void clock_init(void);

/**
 * @brief Turn on the 8 KiB instruction cache in front of flash.
 *
 * Same default 2-way mode the Rust firmware uses.
 */
void icache_init(void);

#endif /* CLOCK_H */
