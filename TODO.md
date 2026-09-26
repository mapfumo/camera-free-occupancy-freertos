# TODO

Satellite A of the [programme](../plan/SIX_MONTH_ROADMAP.md). Sub-gates A1–A4;
A4 is the programme's Gate 6. **A1 (toolchain) done 2026-08-02.**

Pace: roughly one weekend day a fortnight until the flagship passes Gate 5,
then this becomes the main effort. The flagship has right of way.

## A2 — add the ST HAL

- [ ] Vendor `stm32u5xx_hal_driver` alongside the CMSIS drop already in
      `vendor/`, and add a `stm32u5xx_hal_conf.h` enabling only the modules
      actually used.
- [ ] Rewrite the LED blink to go through `HAL_GPIO_*` instead of direct
      register writes. Keep the register version in git history — the diff
      between them is the whole point of the exercise.
- [ ] Configure the clock tree properly: 160 MHz to match the Rust firmware.
      Right now `SystemCoreClock` is 4 MHz, the boot default. Any later
      comparison of the two implementations is meaningless until they run at
      the same speed.
- [ ] Set up SysTick and replace `crude_delay` with a real millisecond tick.

## A2 (cont.) — FreeRTOS

- [ ] Vendor the kernel; use the **`ARM_CM33_NTZ`** port (non-TrustZone).
- [ ] `xTaskCreate` blinky. Native API only — no CMSIS-RTOS2 wrapper.
- [ ] Two tasks, a queue between them, a semaphore.
- [ ] Turn on `configCHECK_FOR_STACK_OVERFLOW` and
      `configUSE_TRACE_FACILITY` from the start, not after the first crash.
- [ ] Size the task stacks by measuring `uxTaskGetStackHighWaterMark`, not by
      guessing.
- [ ] Check NVIC priorities against `configMAX_SYSCALL_INTERRUPT_PRIORITY`
      *before* calling any `...FromISR` API. Getting this wrong corrupts the
      kernel in ways that take days to find.

## A3 — sensors under FreeRTOS

- [ ] VL53L5CX ULD under FreeRTOS. The platform layer already exists in Rust
      in the flagship — this is the C equivalent, and comparing the two is
      worth writing up.
- [ ] Priority-inheriting mutex on the shared I2C bus.
- [ ] Frame-ready via task notification or `xQueueSendFromISR`, not a polled
      flag.
- [ ] Start the comparison notes while both designs are fresh, not at A4.

## Housekeeping

- [ ] `TROUBLESHOOTING.md` is still the scaffold stub.
- [ ] Consider splitting the flagship's sensor conversion maths into a
      dependency-free crate — this repo will want the same arithmetic in C,
      and that would give one reference implementation to check against.
