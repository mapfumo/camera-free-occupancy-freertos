/**
 * @file main.c
 * @brief Step 2a of the FreeRTOS satellite: the same blinky, through ST's HAL,
 *        at 160 MHz, with a real millisecond tick.
 *
 * Step 1 (commit 34a3213) did this with direct register writes. Diff the two:
 *
 *   git diff 34a3213 -- src/main.c
 *
 * What the HAL replaced:
 *
 *   RCC->AHB2ENR1 |= ...; (void)RCC->AHB2ENR1;   ->  __HAL_RCC_GPIOH_CLK_ENABLE()
 *   MODER / OTYPER bit-twiddling                 ->  a GPIO_InitTypeDef + HAL_GPIO_Init()
 *   GPIOH->BSRR = 1 << (pin + 16)                ->  HAL_GPIO_WritePin(..., GPIO_PIN_RESET)
 *   crude_delay(2000000)                         ->  HAL_Delay(500)
 *
 * What it did NOT hide: the clock still has to be enabled, the pins are still
 * active low, and BSRR is still what HAL_GPIO_WritePin writes (open
 * stm32u5xx_hal_gpio.c and look: it is one line). The HAL is a naming layer
 * over the same registers, not a different machine.
 *
 * Still no RTOS. FreeRTOS comes in step 2b, once this runs at the right speed
 * on the bench; then a wrong blink rate has only one suspect.
 *
 * LD6 (red) is PH6 and LD7 (green) is PH7, both **active low**.
 */

#include "clock.h"
#include "rtt.h"

#include "stm32u5xx_hal.h"

#define LED_PORT GPIOH
#define LED_RED GPIO_PIN_6   /* LD6 */
#define LED_GREEN GPIO_PIN_7 /* LD7 */

/* Active low, so "on" is RESET (pin low). Naming it once here stops the
 * inversion leaking into every call site. */
#define LED_ON GPIO_PIN_RESET
#define LED_OFF GPIO_PIN_SET

/**
 * @brief The 1 ms tick.
 *
 * The startup file points the SysTick vector at a weak Default_Handler (an
 * infinite loop); defining this function overrides it. HAL_Init() arms
 * SysTick for a 1 ms period, and HAL_IncTick() advances the counter that
 * HAL_GetTick() and HAL_Delay() read.
 *
 * In step 2b FreeRTOS needs SysTick for its own tick, and this handler moves
 * (see TODO, "Decide the HAL timebase").
 */
void SysTick_Handler(void) {
    HAL_IncTick();
}

static void leds_init(void) {
    __HAL_RCC_GPIOH_CLK_ENABLE(); /* includes the read-back from step 1 */

    /* Set the output level BEFORE making the pins outputs. Otherwise they come
     * up driving whatever ODR holds (0 = LED on) for a moment. Invisible on an
     * LED; on a pin driving a relay or a reset line, it is a glitch. */
    HAL_GPIO_WritePin(LED_PORT, LED_RED | LED_GREEN, LED_OFF);

    GPIO_InitTypeDef gpio = {0};      /* zeroed: unset fields would be stack garbage */
    gpio.Pin = LED_RED | LED_GREEN;   /* both pins, one call: it is a bitmask */
    gpio.Mode = GPIO_MODE_OUTPUT_PP;  /* MODER = 01 and OTYPER = 0, as in step 1 */
    gpio.Pull = GPIO_NOPULL;          /* push-pull drives both ways; no pull needed */
    gpio.Speed = GPIO_SPEED_FREQ_LOW; /* slow edges: less EMI, plenty for an LED */
    HAL_GPIO_Init(LED_PORT, &gpio);
}

int main(void) {
    /* HAL_Init: sets the NVIC priority grouping (4 bits preempt, 0 sub, which
     * is also what FreeRTOS wants), and arms SysTick for 1 ms at the current
     * clock, still the 4 MHz boot clock at this point. Must come before any
     * other HAL call, because they use HAL_GetTick() for their timeouts. */
    HAL_Init();

    clock_init();  /* 4 MHz -> 160 MHz; re-arms SysTick at the new speed */
    icache_init(); /* without it, flash wait states dominate (18.5 vs 8.2 ms per
                      inference on the Rust side) */

    rtt_init();
    leds_init();

    rtt_println("");
    rtt_println("freertos-u585 - step 2a: ST HAL, 160 MHz, no RTOS yet");
    rtt_print("  SystemCoreClock: ");
    rtt_print_int((int)SystemCoreClock); /* expect 160000000 */
    rtt_println(" Hz");
    rtt_println("  expect one tick line per 500 ms; LEDs alternate at 1 Hz");
    rtt_println("");

    uint32_t tick = 0u;

    for (;;) {
        HAL_GPIO_WritePin(LED_PORT, LED_RED, (tick % 2u) == 0u ? LED_ON : LED_OFF);
        HAL_GPIO_WritePin(LED_PORT, LED_GREEN, (tick % 2u) != 0u ? LED_ON : LED_OFF);

        /* HAL_GetTick() alongside the count: the gap between lines should be
         * 500 ms. If it reads 500 but the LEDs blink 40x slower or faster,
         * the clock is wrong and the tick was armed for the wrong speed. */
        rtt_print("tick ");
        rtt_print_int((int)tick);
        rtt_print("  at ");
        rtt_print_int((int)HAL_GetTick());
        rtt_println(" ms");

        tick++;
        HAL_Delay(500); /* a real 500 ms now, unlike crude_delay. Still blocking:
                           the CPU spins. Giving that time to other work is
                           what FreeRTOS's vTaskDelay adds in 2b. */
    }
}
