# TODO

Satellite A of the [programme](../plan/SIX_MONTH_ROADMAP.md). Sub-gates A1–A4;
A4 is the programme's Gate 6. **A1 (toolchain) done 2026-08-02.**

Pace: roughly one weekend day a fortnight until the flagship passes Gate 5,
then this becomes the main effort. The flagship has right of way.

## Resume here (last session 2026-12-31)

A4 written off-board and host-tested (see "A4" below): model, encode,
debounce, telemetry, five tasks; the C pipeline matches a Rust log frame
for frame. Next is the board, from Wed 6 Jan when Gate 7 releases it:
flash, check the monitor, then the Gate 6 measurements. Gate 6 by ~13 Jan.
Plan: finish 28 Feb 2027 (accelerated: ~18 Jan).

## A2 — add the ST HAL

- [x] ~~Vendor `stm32u5xx_hal_driver` alongside the CMSIS drop already in
      `vendor/`, and add a `stm32u5xx_hal_conf.h` enabling only the modules
      actually used.~~ 2026-12-05: HAL v1.6.3 (pairs with the CMSIS v1.4.3
      drop), built as its own `stm32_hal` library with ST's warnings
      silenced; `src/stm32u5xx_hal_conf.h` enables CORTEX, RCC, PWR, FLASH,
      GPIO, ICACHE (+ EXTI, DMA). Compiles; nothing calls it yet.
- [x] Rewrite the LED blink to go through `HAL_GPIO_*` instead of direct
      register writes. *Done 2026-12-05 (f73c54e), runs on the board.* Keep the register version in git history — the diff
      between them is the whole point of the exercise.
- [x] *Done 2026-12-05 (`src/clock.c`): RTT prints SystemCoreClock
      160000000, ticks 501 ms apart by HAL_GetTick and by the host clock.* Configure the clock tree properly: 160 MHz to match the Rust firmware.
      Right now `SystemCoreClock` is 4 MHz, the boot default. Any later
      comparison of the two implementations is meaningless until they run at
      the same speed.
- [x] Set up SysTick and replace `crude_delay` with a real millisecond tick.
      *Done (HAL_Delay on SysTick; it waits one extra tick by design).*
- [x] *Done (`icache_init`).* Turn on ICACHE, as the Rust firmware does (`clock::enable_icache`).
      Without it the inference comparison measures flash wait states.

## A2 (cont.) — FreeRTOS

- [x] ~~Vendor the kernel; use the **`ARM_CM33_NTZ`** port (non-TrustZone).~~
      2026-12-05: V11.3.3, only the files this board uses (core, include,
      `portable/GCC/ARM_CM33_NTZ/non_secure`, `heap_4`). `src/FreeRTOSConfig.h`
      written; the kernel compiles against it with no warnings, but is
      not linked into the firmware until step 2b.
- [x] *Done 2026-12-06: HAL tick on TIM6 (`src/hal_timebase_tim6.c`); kernel
      and HAL ticks agree to the millisecond on the board.*
      **Decide the HAL timebase before FreeRTOS goes in.** HAL_Init() takes
      SysTick for `HAL_GetTick()`/`HAL_Delay()`, and the FreeRTOS port wants
      SysTick for the kernel tick. The usual answer is to move the HAL's tick
      to a spare timer (TIM6/TIM7, `HAL_InitTick` override) and give SysTick
      to the kernel. Deciding it late is a classic source of `HAL_Delay`
      hanging forever inside a task.
- [x] `xTaskCreate` blinky. Native API only — no CMSIS-RTOS2 wrapper.
- [x] Two tasks, a queue between them, a semaphore. *2026-12-06: ticker ->
      queue -> led, plus a mutex (priority-inheriting semaphore) around RTT.*
- [x] Turn on `configCHECK_FOR_STACK_OVERFLOW` and
      `configUSE_TRACE_FACILITY` from the start, not after the first crash.
      *Overflow detection proven: `-DSTACK_OVERFLOW_TEST=ON` faults with
      CFSR = 0x00100000 (STKOF, the M33's PSPLIM).*
- [~] Size the task stacks by measuring `uxTaskGetStackHighWaterMark`, not by
      guessing. *Measured: 22-36 words used of 256. The A2 tasks are
      throwaway, so the real sizing happens on A3's tasks, the same way.*
- [x] (Done in A3 step 3c: I2C1 at 6, tested at 2.) Check NVIC priorities
      against `configMAX_SYSCALL_INTERRUPT_PRIORITY`
      *before* calling any `...FromISR` API. Getting this wrong corrupts the
      kernel in ways that take days to find.

## A3 — sensors under FreeRTOS

- [x] *Step 3a, 2026-12-06: runs on the board (see NOTES).* VL53L5CX ULD under FreeRTOS. The platform layer already exists in Rust
      in the flagship — this is the C equivalent, and comparing the two is
      worth writing up.
- [x] Priority-inheriting mutex on the shared I2C bus. *Exercised in 3b:
      tof's waits bounded by one thermal transfer (9–10 ms).*
- [x] **3b:** AMG8833 driver in C, its own task, mailbox pairing with the
      ToF, per-device bus-wait stats, host test for the conversions.
      *2026-12-06, runs on the board (see NOTES: starvation, not contention).*
- [x] **3c:** Frame-ready via task notification or `xQueueSendFromISR`, not a polled
      flag. *Done 2026-12-07: CPU 79% -> 0.6%, frame gap unchanged (the bus
      is the limit); priority rule tested, configASSERT catches it.* *The SATEL's INT pin is not wired and stays that way (wiring
      means working at the head). Instead: interrupt-driven I2C
      (HAL_I2C_Mem_Read_IT) with the completion callback notifying the
      task. Same FromISR + NVIC-priority lesson, and it removes the 123 ms
      per frame the CPU now spends spinning on the bus (62% of each 200 ms).*
- [x] Start the comparison notes while both designs are fresh, not at A4.
      *Done 2026-12-31 (NOTES, "A3 — comparison notes"); ends with the
      list to carry into A4.*

## A4 — the full firmware (Gate 6)

Written off-board 2026-12-31 while Gate 7 holds the board (until Mon 4 Jan).

- [x] Model in: vendor/ai_model copied unchanged from coworkos (v3,
      signature 0x484118ab97bfb1cc); ST runtime linked from the ST Edge AI
      install; `src/model.c` wraps it as `inference/mod.rs` does.
- [x] Ports of `encode.rs` (plus the ToF column flip), `debounce.rs` and
      `telemetry.rs` (byte-identical JSON line, USART1 115200).
- [x] Five tasks: tof 4, thermal 3, inference 2, telemetry 1, monitor 1;
      pair queue (2) and report queue (4), copies only.
- [x] Carry-into-A4 1: pairing kept as the mailbox, documented in main.c;
      pairs with thermal older than 250 ms are skipped.
- [x] Carry-into-A4 2: a failed thermal read is counted and skipped, as
      fused_stream, never fatal.
- [x] Host parity: `tests/replay_rust_log.py` replays a Rust log through
      the C pipeline (`tests/host_pipeline.c`). On the 16-minute boot
      fixture: encode identical to tools/encode.py, softmax within 1.3e-7,
      0 class and 0 report mismatches over 4,783 frames and 958 reports.
- [x] Builds clean: 184 KB flash at -Og, 178 KB at -Os (`-DOPT_FLAG=-Os`,
      matching Rust's opt-level "s"); RAM 49 KB, 32 KB of it heap.
- [ ] On the board (after 6 Jan): flash, check RTT boot, model init and
      the monitor; stack high-water marks, then trim INFER_STACK_WORDS.
- [ ] On-board parity: the C firmware's JSON lines through the bridge;
      a stretch side by side with the Rust run's states.
- [ ] Measurements for the Gate 6 table, both firmwares at the same scope
      (carry-into-A4 5): flash/RAM, inference us, CPU per task, heartbeat
      jitter, stalled-I2C behaviour. Rust has the display and IMU; build a
      fused_stream variant without them, or account for them, before
      comparing sizes.
- [ ] Carry-into-A4 3: the "C callback cannot await" experiment.
- [ ] The newlib stdio warnings now also come from the ST runtime
      (stai_internal.o pulls in stdio); check what it costs in flash.

## Housekeeping

- [ ] `TROUBLESHOOTING.md` is still the scaffold stub.
- [ ] The link prints newlib warnings (`_close/_lseek/_read/_write is not
      implemented`). Harmless (nosys stubs, present since step 1 with this
      toolchain), but they will hide a real warning one day: provide empty
      stubs in a `syscalls.c` or find what pulls them in.
- [ ] Consider splitting the flagship's sensor conversion maths into a
      dependency-free crate — this repo will want the same arithmetic in C,
      and that would give one reference implementation to check against.
