/**
 * @file runtime_stats.c
 * @brief Clocks for measuring CPU use: TIM2 for FreeRTOS, DWT for ISRs.
 *
 * ## FreeRTOS run-time stats (TIM2, 1 MHz)
 *
 * With configGENERATE_RUN_TIME_STATS the kernel reads a counter at every
 * context switch and adds the elapsed count to the task being switched out.
 * It needs a counter that runs much faster than the 1 ms tick (or short
 * slices round to nothing) and does not wrap often. TIM2 is a 32-bit timer:
 * at 1 MHz (1 us resolution) it wraps after 71 minutes, and the kernel's
 * unsigned subtraction survives the wrap. The monitor only ever uses
 * differences over 5 s windows.
 *
 * ## What the kernel's numbers miss: interrupts
 *
 * The kernel only counts at context switches. An interrupt handler's time is
 * charged to whichever task it interrupted, usually idle, so "idle 90%" can
 * hide ISR work. With interrupt-driven I2C the ISR is exactly the cost being
 * moved around, so it is measured separately with the core's cycle counter
 * (DWT CYCCNT, 160 MHz) at entry and exit of the I2C handlers (i2c_bus.c).
 */

#include "runtime_stats.h"

#include "stm32u5xx_hal.h"

void runtime_stats_timer_init(void) {
    /* Cycle counter: on by default under a debugger, not without one. */
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

    /* TIM2 on APB1, undivided (clock.c), so its clock is PCLK1 = 160 MHz. */
    __HAL_RCC_TIM2_CLK_ENABLE();
    TIM2->CR1 = 0;
    TIM2->PSC = (HAL_RCC_GetPCLK1Freq() / 1000000u) - 1u; /* -> 1 MHz */
    TIM2->ARR = 0xFFFFFFFFu;                              /* full 32 bits */
    TIM2->CNT = 0;
    TIM2->EGR = TIM_EGR_UG; /* load PSC now (it is buffered until an update) */
    TIM2->CR1 = TIM_CR1_CEN;
}

uint32_t runtime_stats_now(void) {
    return TIM2->CNT;
}
