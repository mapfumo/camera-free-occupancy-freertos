/**
 * @file hal_timebase_tim6.c
 * @brief The HAL's 1 ms tick on TIM6, so FreeRTOS can have SysTick.
 *
 * ## The conflict this resolves
 *
 * Two pieces of code both want to own SysTick:
 *
 *   - the HAL, for HAL_GetTick() / HAL_Delay() and every HAL timeout;
 *   - the FreeRTOS port, which defines SysTick_Handler itself and uses it to
 *     drive the scheduler.
 *
 * They cannot share it. The kernel stops SysTick around critical work and
 * reprograms it when the scheduler starts, so a HAL tick on SysTick would
 * stall or drift; and two SysTick_Handler definitions will not even link.
 *
 * The standard answer (CubeMX does exactly this when you pick FreeRTOS) is to
 * give the HAL a different timer. TIM6 is a "basic" timer: no pins, no
 * capture/compare, nothing else would want it. This file is ST's
 * stm32u5xx_hal_timebase_tim_template.c, tidied and commented.
 *
 * ## How the override works
 *
 * HAL_InitTick() is declared __weak in stm32u5xx_hal.c, with a SysTick
 * implementation. Defining a non-weak HAL_InitTick here replaces it at link
 * time; nothing has to be told. HAL_Init() calls it, and so does
 * HAL_RCC_ClockConfig() after changing the clock, so TIM6 is re-armed at the
 * right speed automatically after clock_init().
 *
 * TIM6's interrupt runs at TICK_INT_PRIORITY (15, the least urgent). It calls
 * no FreeRTOS API, so it is outside the configMAX_SYSCALL_INTERRUPT_PRIORITY
 * rule, but 15 satisfies the rule anyway.
 */

#include "stm32u5xx_hal.h"

static TIM_HandleTypeDef tim6;

/* Called from the vector table: the startup file names this slot
 * TIM6_IRQHandler and points it at Default_Handler (weak) until now. */
void TIM6_IRQHandler(void);

HAL_StatusTypeDef HAL_InitTick(uint32_t TickPriority) {
    /* Out-of-range priority is the caller's bug; refuse it rather than let
     * the NVIC silently truncate it to 4 bits. */
    if (TickPriority >= (1UL << __NVIC_PRIO_BITS)) {
        return HAL_ERROR;
    }

    __HAL_RCC_TIM6_CLK_ENABLE(); /* unclocked at reset, like every peripheral */

    /* TIM6 sits on APB1. STM32 rule: a timer's clock is PCLK when the APB
     * prescaler is 1, and 2 x PCLK otherwise. With clock.c's setting (APB1
     * undivided) that is 160 MHz after clock_init(), 4 MHz before it. */
    RCC_ClkInitTypeDef clk;
    uint32_t flash_latency;
    HAL_RCC_GetClockConfig(&clk, &flash_latency);
    uint32_t timer_hz = HAL_RCC_GetPCLK1Freq();
    if (clk.APB1CLKDivider != RCC_HCLK_DIV1) {
        timer_hz *= 2u;
    }

    /* Two-stage division to 1 kHz:
     *   prescaler: timer_hz -> 100 kHz counter clock (160 MHz / 1600)
     *   period:    100 counts -> an update event every 1 ms
     * Both registers hold "value - 1", because the hardware counts 0..N. */
    tim6.Instance = TIM6;
    tim6.Init.Prescaler = (timer_hz / 100000u) - 1u;
    tim6.Init.Period = (100000u / 1000u) - 1u;
    tim6.Init.ClockDivision = 0;
    tim6.Init.CounterMode = TIM_COUNTERMODE_UP; /* basic timers only count up */

    /* Base_Init also leaves the handle READY again on a second call, which is
     * what lets HAL_RCC_ClockConfig re-arm the timer at the new clock. */
    if (HAL_TIM_Base_Init(&tim6) != HAL_OK) {
        return HAL_ERROR;
    }
    if (HAL_TIM_Base_Start_IT(&tim6) != HAL_OK) {
        return HAL_ERROR;
    }

    HAL_NVIC_SetPriority(TIM6_IRQn, TickPriority, 0);
    HAL_NVIC_EnableIRQ(TIM6_IRQn);

    uwTickPrio = TickPriority; /* the HAL's record of the tick priority */
    return HAL_OK;
}

/* Low-power code calls these to stop the tick waking the core. Overridden for
 * the same reason as HAL_InitTick: the weak versions touch SysTick, which now
 * belongs to the kernel. */
void HAL_SuspendTick(void) {
    __HAL_TIM_DISABLE_IT(&tim6, TIM_IT_UPDATE);
}

void HAL_ResumeTick(void) {
    __HAL_TIM_ENABLE_IT(&tim6, TIM_IT_UPDATE);
}

/* The HAL's interrupt dispatcher reads TIM6's status flags, clears the one
 * that fired, and calls the matching callback below. Forgetting to clear the
 * flag (if you wrote this by hand) re-enters the interrupt forever: the core
 * then never runs anything else, and the symptom is "main stopped". */
void TIM6_IRQHandler(void) {
    HAL_TIM_IRQHandler(&tim6);
}

/* Weak in the HAL; called for every timer's update event. Only TIM6 is in use,
 * but check anyway, so adding a second timer later does not quietly speed up
 * the HAL's clock. */
void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim) {
    if (htim->Instance == TIM6) {
        HAL_IncTick();
    }
}
