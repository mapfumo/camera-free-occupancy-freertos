/**
 * @file main.c
 * @brief Step 1 of the FreeRTOS satellite: prove the C toolchain.
 *
 * No RTOS yet, and deliberately no vendor HAL either. This blinks an LED and
 * prints over RTT by writing to hardware registers directly.
 *
 * ## Why no HAL for the first step
 *
 * The roadmap is explicit that the C-side toolchain is the real cost of this
 * satellite — ST's HAL, the build system, and a different debug story all
 * arrive at once, and the HAL is arguably the larger of the two unfamiliar
 * things next to FreeRTOS itself.
 *
 * So they arrive one at a time. This step answers exactly one question: *can
 * we compile, link, flash and observe C on this board?* Every line here is
 * ours or CMSIS, so a failure has nowhere to hide. The HAL comes next, and its
 * value will be visible by contrast — you cannot appreciate what a layer saves
 * you until you have written the thing it replaces.
 *
 * The Rust firmware in `coworkos` reaches the same registers through
 * `embassy-stm32`. Comparing this file against its equivalent there is the
 * whole point of the satellite.
 *
 * ## What the hardware needs, in order
 *
 * 1. Enable the clock to GPIO port H. Peripherals wake up unclocked on STM32 —
 *    a very common first bug is configuring a peripheral that is not running
 *    and watching the writes evaporate.
 * 2. Set the two LED pins to push-pull output.
 * 3. Toggle them.
 *
 * LD6 (red) is PH6 and LD7 (green) is PH7, both **active low** — driving the
 * pin low lights the LED.
 */

#include "rtt.h"

#include "stm32u585xx.h"

/** LD6, red. */
#define LED_RED_PIN 6u
/** LD7, green. */
#define LED_GREEN_PIN 7u

/**
 * @brief Crude blocking delay.
 *
 * Counts instructions rather than measuring time, so it is only approximately
 * right and changes with compiler flags. That is acceptable here and nowhere
 * else: replacing this with a real timer, and then with an RTOS delay that
 * lets other work run, is a large part of what the next steps are about.
 *
 * `volatile` stops the optimiser deleting a loop with no effect.
 */
static void crude_delay(volatile uint32_t iterations) {
    while (iterations-- > 0u) {
        __asm volatile("nop");
    }
}

/**
 * @brief Configure PH6 and PH7 as push-pull outputs.
 */
static void leds_init(void) {
    /* 1. Clock the port. Without this every register write below is discarded
     *    silently — no fault, no warning, just a pin that never moves. */
    RCC->AHB2ENR1 |= RCC_AHB2ENR1_GPIOHEN;

    /* A read-back after enabling a peripheral clock is the documented way to
     * guarantee the write has landed before the peripheral is used. The bus
     * can post writes, so the next instruction may otherwise run too early. */
    (void)RCC->AHB2ENR1;

    /* 2. MODER holds two bits per pin: 00 input, 01 output, 10 alternate
     *    function, 11 analog. Clear both bits, then set output. */
    GPIOH->MODER &= ~((3u << (LED_RED_PIN * 2u)) | (3u << (LED_GREEN_PIN * 2u)));
    GPIOH->MODER |= (1u << (LED_RED_PIN * 2u)) | (1u << (LED_GREEN_PIN * 2u));

    /* 3. Push-pull rather than open-drain: the pin drives both high and low,
     *    so no external pull-up is needed. One bit per pin, 0 = push-pull. */
    GPIOH->OTYPER &= ~((1u << LED_RED_PIN) | (1u << LED_GREEN_PIN));

    /* 4. Start with both LEDs off. Active low, so "off" is driving high. */
    GPIOH->BSRR = (1u << LED_RED_PIN) | (1u << LED_GREEN_PIN);
}

/**
 * @brief Turn one LED on or off.
 *
 * Writes BSRR rather than read-modify-writing ODR. BSRR sets bits from its low
 * half and clears them from its high half, in a single atomic store — so two
 * pieces of code touching different pins on the same port cannot corrupt each
 * other. With ODR they could: read, read, write, write, and one update is
 * lost. That matters little now and matters a great deal once an RTOS can
 * preempt between those instructions.
 */
static void led_set(uint32_t pin, int on) {
    if (on) {
        GPIOH->BSRR = (1u << (pin + 16u)); /* high half: clear the pin -> lit */
    } else {
        GPIOH->BSRR = (1u << pin); /* low half: set the pin -> dark */
    }
}

int main(void) {
    rtt_init();
    leds_init();

    rtt_println("");
    rtt_println("freertos-u585 — step 1: plain C, no RTOS, no HAL");
    rtt_println("  target : STM32U585AI, Cortex-M33");
    rtt_print("  SystemCoreClock: ");
    rtt_print_int((int)SystemCoreClock);
    rtt_println(" Hz");
    rtt_println("  LD6 (red) = PH6, LD7 (green) = PH7, both active low");
    rtt_println("");

    uint32_t tick = 0u;

    for (;;) {
        /* Alternate the two LEDs, so a stuck program is obvious: one LED
         * frozen on is a very different picture from two alternating. */
        led_set(LED_RED_PIN, (tick % 2u) == 0u);
        led_set(LED_GREEN_PIN, (tick % 2u) != 0u);

        rtt_print("tick ");
        rtt_print_int((int)tick);
        rtt_println("");

        tick++;
        crude_delay(2000000u);
    }
}
