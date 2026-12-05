/**
 * @file clock.c
 * @brief 160 MHz from HSI16, through ST's HAL.
 *
 * Read this next to coworkos's `firmware/src/clock.rs`. The Rust version fills
 * in a `Config` struct and `embassy_stm32::init()` does every step below in
 * one call, in the right order. Here the order is ours to get right, and the
 * order matters:
 *
 *   1. Raise the core voltage (RANGE1) BEFORE raising the frequency. The other
 *      way round, the core briefly runs faster than its supply allows, which
 *      can work on the bench and fail in the field.
 *   2. Start the PLL and wait for it to lock.
 *   3. Set flash wait states, THEN switch SYSCLK to the PLL. Flash is far
 *      slower than 160 MHz; switch first and the core fetches instructions
 *      faster than flash can supply them, which shows up as random faults.
 *      HAL_RCC_ClockConfig() takes the latency as an argument and does these
 *      two in the safe order for us.
 *
 * The arithmetic, same as the Rust file:
 *
 *   HSI16 = 16 MHz
 *   / PLLM 1   = 16 MHz into the PLL   (must be 4-16 MHz: PLLRGE range 1)
 *   x PLLN 20  = 320 MHz VCO           (must be 128-544 MHz)
 *   / PLLR 2   = 160 MHz SYSCLK        (the U585's maximum)
 */

#include "clock.h"

#include "stm32u5xx_hal.h"

/** Park here if the clock cannot be set: blinking would need a working clock. */
static void clock_fail(void) {
    __disable_irq();
    for (;;) {
    }
}

void clock_init(void) {
    /* --- 1. Voltage scaling --------------------------------------------- */

    /* PWR is a peripheral like any other on STM32: unclocked at reset, so its
     * registers ignore writes until this. (The same trap as the GPIO clock in
     * step 1, one level further down.) */
    __HAL_RCC_PWR_CLK_ENABLE();

    /* RANGE1 (SCALE1) is required above 110 MHz. This call waits until the
     * regulator reports the new voltage is reached. */
    if (HAL_PWREx_ControlVoltageScaling(PWR_REGULATOR_VOLTAGE_SCALE1) != HAL_OK) {
        clock_fail();
    }

    /* --- 2. Oscillator and PLL ------------------------------------------ */

    /* `= {0}` matters: these HAL structs have more fields than we set, and a
     * stack variable's unset fields are garbage, not zero. The HAL would
     * happily program that garbage into a register. */
    RCC_OscInitTypeDef osc = {0};

    osc.OscillatorType = RCC_OSCILLATORTYPE_HSI; /* only touch HSI; leave MSI etc. alone */
    osc.HSIState = RCC_HSI_ON;
    osc.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT; /* factory trim */

    osc.PLL.PLLState = RCC_PLL_ON;
    osc.PLL.PLLSource = RCC_PLLSOURCE_HSI;
    /* The EPOD booster (needed above 55 MHz in RANGE1) wants a 4-16 MHz
     * input: HSI16 / 1 = 16 MHz is in range. The HAL turns the booster on
     * itself when it sees RANGE1/2 (BOOSTEN in stm32u5xx_hal_rcc.c). */
    osc.PLL.PLLMBOOST = RCC_PLLMBOOST_DIV1;
    osc.PLL.PLLM = 1;
    osc.PLL.PLLN = 20;
    osc.PLL.PLLP = 2; /* PLL1_P and _Q feed peripherals we do not use yet... */
    osc.PLL.PLLQ = 2; /* ...but must hold legal values; 2 is legal and harmless */
    osc.PLL.PLLR = 2; /* PLL1_R is the one that becomes SYSCLK */
    osc.PLL.PLLRGE = RCC_PLLVCIRANGE_1; /* tells the PLL its input is 8-16 MHz */
    osc.PLL.PLLFRACN = 0;               /* integer multiply only */

    if (HAL_RCC_OscConfig(&osc) != HAL_OK) {
        clock_fail();
    }

    /* --- 3. Switch SYSCLK, set the bus dividers and the flash latency --- */

    RCC_ClkInitTypeDef clk = {0};

    clk.ClockType = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_PCLK1 |
                    RCC_CLOCKTYPE_PCLK2 | RCC_CLOCKTYPE_PCLK3;
    clk.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
    clk.AHBCLKDivider = RCC_SYSCLK_DIV1; /* HCLK  = 160 MHz (matches ahb_pre DIV1) */
    clk.APB1CLKDivider = RCC_HCLK_DIV1;  /* PCLK1 = 160 MHz (apb1_pre DIV1) */
    clk.APB2CLKDivider = RCC_HCLK_DIV1;  /* PCLK2 = 160 MHz (apb2_pre DIV1) */
    clk.APB3CLKDivider = RCC_HCLK_DIV1;  /* PCLK3 = 160 MHz (apb3_pre DIV1) */

    /* 4 wait states: what RM0456's flash latency table gives for 160 MHz in
     * RANGE1. Embassy derives this number; here it is written down. */
    if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_4) != HAL_OK) {
        clock_fail();
    }

    /* HAL_RCC_ClockConfig has updated the global SystemCoreClock to 160 MHz
     * and re-armed SysTick for 1 ms at the new speed (HAL_InitTick). Before
     * this, HAL_Delay(1) would have lasted 1 ms at 4 MHz only by luck. */
}

void icache_init(void) {
    /* The cache comes out of reset off. HAL_ICACHE_Enable() starts in the
     * default 2-way set-associative mode, which is what clock.rs gets by
     * only setting EN. Ignoring the return: the only failure is "already
     * busy invalidating", which cannot happen this early. */
    (void)HAL_ICACHE_Enable();
}
