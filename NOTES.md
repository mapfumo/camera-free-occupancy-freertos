# Notes

Running record of findings. Newest step last.

---

## Step 1 — plain C on the U585 (2026-08-02)

Goal from the roadmap: *"finishing this month able to build and flash C on the
U585 is success."* Done in one session, which was not the expectation — the
groundwork already laid on the Rust side did most of the work.

**Result:** 2184 bytes of flash, 2688 bytes of RAM (2.6 KB of which is the RTT
buffer), LEDs alternating, log streaming.

### What made it fast

probe-rs already worked, the ST-LINK was already trusted, and the board was
already known-good. The roadmap warns that the C toolchain arrives all at once
— ST's HAL, the build system, and a different debug story — and that is true,
but two of those three were already solved by the flagship. The remaining piece
was genuinely just the compiler and the linker.

### SystemCoreClock reads 4 MHz

Worth noticing rather than fixing. The U585 boots on its 4 MHz internal
oscillator (MSIS), and nothing here touches the clock tree. The Rust firmware
climbs to 160 MHz from HSI16 through PLL1_R, which is forty times faster.

That difference is not a defect, it is the honest starting point: CMSIS gives
you register definitions and a startup file, and *nothing else*. Every clock,
every peripheral, every pin is yours to configure. `embassy_stm32::init()`
doing that in one call is exactly the kind of thing this satellite exists to
make visible.

### The RTT symbol has to be called `_SEGGER_RTT`

Cost one confusing cycle. The first version named the control block `rtt_cb`,
which worked perfectly and was completely invisible: firmware ran, LEDs
blinked, probe-rs flashed it and printed nothing at all.

Host tools locate the RTT control block by looking for a symbol named exactly
`_SEGGER_RTT` in the ELF, and only fall back to scanning RAM for the magic
string if it is absent. probe-rs found no symbol and did not scan, so it had
nothing to attach to.

The lesson generalises past RTT: when a tool discovers something by convention
rather than configuration, the convention *is* the interface, and getting it
subtly wrong fails silently rather than loudly.

### Two things in the RTT implementation worth keeping

**The ID string is written byte by byte at runtime, not as an initialiser.**
If the literal `"SEGGER RTT"` existed in flash as well as RAM, a host scanning
memory could match the flash copy — which is not a control block — and then
read nonsense from whatever followed it.

**A memory barrier before publishing the write offset.** The host reads this
memory over SWD *while the CPU runs*. If the new offset became visible before
the data it refers to, the host would be entitled to read bytes not yet
written. One `dmb` makes the ordering explicit instead of hoping the compiler
and the store buffer agree with the intent.

### Newlib warnings that are noise

The link emits `_close is not implemented and will always fail` and three
siblings, from `nosys.specs`. The linker itself notes these do not account for
garbage collection — and `nm` on the final binary confirms none of those
symbols survive. Verified rather than assumed, because "probably fine" about a
linker warning is how a real problem gets ignored later.

### BSRR rather than ODR for the LEDs

Setting a GPIO by read-modify-writing ODR is the obvious approach and is
race-prone: read, read, write, write, and one update is lost. BSRR sets bits
from its low half and clears them from its high half in a single atomic store,
so two pieces of code touching different pins on the same port cannot corrupt
each other.

It matters little in a single-threaded blink loop. It matters a great deal from
step 3 onward, when an RTOS can preempt between those instructions — so the
habit is worth forming now rather than debugging later.

---

## Step 2 prep — HAL and kernel vendored, board-free (2026-12-05)

Done while the flagship's U585 runs its Gate 5 checkpoint, so nothing here
has touched hardware yet.

- **ST HAL v1.6.3** in `vendor/stm32u5xx_hal_driver`, the release that goes
  with the CMSIS v1.4.3 drop from step 1. All of it is vendored (14 MB of
  text, which compresses well in git), but only the modules switched on in
  `src/stm32u5xx_hal_conf.h` are compiled. That file is ST's template with
  every module commented out except the A2 set — the template enables all
  58, which would compile the whole HAL for a blinky.
- The HAL is its **own CMake library with `-w`**. Its warnings are ST's to
  fix; under this project's `-Wextra -Wshadow -Wdouble-promotion` they would
  be a wall that hides ours. Our code keeps the strict flags.
- **FreeRTOS V11.3.3** in `vendor/freertos_kernel`: just the core, the
  headers, the `ARM_CM33_NTZ` port and `heap_4`. Not built until there is a
  `FreeRTOSConfig.h`.
- The one trap worth deciding on paper first: **HAL and FreeRTOS both want
  SysTick.** See TODO, "Decide the HAL timebase".

---

## Step 2a — HAL blinky at 160 MHz, on the board (2026-12-05)

Worked first flash. RTT: `SystemCoreClock: 160000000`, tick lines 501 ms
apart by `HAL_GetTick()` and ~504 ms apart by the host's timestamps (RTT
polling latency). Two independent clocks agreeing is the real test: a wrong
PLL setting with a tick armed for the assumed speed would make them disagree
by up to 40x. The extra 1 ms is `HAL_Delay` adding a tick so a delay is
never shorter than asked.

Size: 2.2 KB (registers) -> 8.3 KB flash (HAL GPIO + RCC + PWR + ICACHE).

Flashing with both ST-LINKs plugged in needs `--probe 0483:374e:...` (the
U585's STLink V3), or probe-rs stops at an interactive prompt.

---

## Step 2b — FreeRTOS on the board (2026-12-06)

Worked first flash: three tasks, a queue, a mutex.

- **TrustZone setting confirmed:** `configENABLE_TRUSTZONE 0`,
  `configRUN_FREERTOS_SECURE_ONLY 0` — the first context switch went
  through. (Rule for this programme: never touch option bytes on the only
  board; fix the config, not the board.)
- **Ticks 500 ms apart exactly**, not 501 as in 2a: `xTaskDelayUntil` keeps a
  fixed period; `HAL_Delay` adds a tick by design.
- **Two timers agree:** kernel tick (SysTick) and HAL tick (TIM6) print the
  same millisecond every line.
- **Stacks:** ticker 28, led 36, monitor 24, idle 22 words used (of 256 /
  128). Heap: 28,528 B free of 32,768 after creating 3 tasks, the idle task, a
  queue and a mutex — about 4.2 KB, mostly the 1 KiB stacks.
- **Size:** 18.2 KB flash (2a: 8.3 KB), 35.9 KB RAM (32 KB of it the heap).
- **Overflow test** (`-DSTACK_OVERFLOW_TEST=ON`): HardFault with CFSR =
  0x00100000 (bit 20, STKOF) and HFSR = 0x40000000 (FORCED: the UsageFault
  escalated). The M33's PSPLIM catches the overflow in hardware at the first
  bad write, before `configCHECK_FOR_STACK_OVERFLOW`'s context-switch check
  ever gets a chance. On a Cortex-M4 (no PSPLIM) the hook would be the only
  net, and it fires *after* the damage.
- **probe-rs catches the HardFault before our handler prints**: it halts on
  the exception (vector catch) and shows `HardFault_Handler` as frame 0. Read
  the reason directly instead: `probe-rs read --chip STM32U585AIIx b32
  0xE000ED28 1` (CFSR), `0xE000ED2C` (HFSR). They hold until reset.

---

## Step 3a — VL53L5CX under FreeRTOS (2026-12-06)

Worked first flash, on the rig's own sensor (board A, firmware swapped for
the session; `fused_stream` flashed back after).

- **Firmware download (`vl53l5cx_init`): 7.8 s** at 100 kHz. The ULD's waits
  are `vTaskDelay` here, so the CPU is free during them; the transfers
  themselves still spin (below).
- **Frames every 194-199 ms** (5 Hz, jittering by the 5 ms poll interval).
- **`get_ranging_data`: 123 ms per frame**, matching the ~130 ms estimate for
  ~1.4 KB at 100 kHz. With polled (blocking) HAL transfers, that is **62% of
  every 200 ms spent busy-waiting** on I2C. Nothing else needs the CPU yet,
  but inference (8.2 ms) and telemetry will. This is the number step 3c
  should move. (The Rust firmware has the same property: its I2C is
  `new_blocking`.)
- **Plausible data:** 38-44 of 64 zones valid, centre zones 0.8-2.1 m, same
  scene as the training data. First frame after start: 0/64 valid, normal.
- **Stacks:** tof 204 of 512 words at peak (the ULD's call depth). Monitor
  24, idle 22. Heap 28,656 B free of 32,768.
- **Size:** 115 KB flash (84 KB of it the sensor firmware blob inside the
  ULD), 40 KB RAM.

Differences from the Rust version worth writing up:

- **No address shift.** The ULD and the HAL both use the 8-bit address
  (0x52); Embassy wants 7-bit (0x29), so `platform.rs` shifts.
- **No write chunking.** `HAL_I2C_Mem_Write` sends the register address
  itself and handles >255 bytes with hardware reloads; `platform.rs` builds
  256-byte buffers because its write wants address + data in one slice.
- **`WaitMs` yields.** `vTaskDelay` gives the CPU to other tasks;
  `platform.rs` uses `block_for`, which spins.
- **Init must run in a task.** Because `WaitMs` is `vTaskDelay`, no ULD call
  may happen before `vTaskStartScheduler`. The bus set-up moved into the
  task for the same reason.
- **The ULD's structs are static,** not on the task stack: ~2.8 KB together,
  which would overflow a 2 KiB stack outright.

## Step 3b — AMG8833 as a second task on the shared bus (2026-12-06)

`src/amg8833.{h,c}`: the C port of coworkos `amg8833.rs`. Same registers,
same centidegree units, same datasheet reading of the two number formats
(pixels two's complement, thermistor sign-and-magnitude). The conversions are
`static inline` in the header so `tests/test_amg8833.c` runs them on the PC:

    gcc -std=c11 -Wall -Wextra -Werror -I src tests/test_amg8833.c -o build/test_amg8833 && build/test_amg8833

13 checks pass, including the saturation case that was a real bug in the
Rust version (2047 x 25 does not fit int16). The Rust tests still cannot
run (the crate only builds for Cortex-M); here the maths is reachable.

Tasks: tof (3) starts the bus, then creates thermal (2), which probes
0x68/0x69 and reads at 10 Hz with `xTaskDelayUntil` into a **one-slot
mailbox** (`xQueueOverwrite` / `xQueuePeek`). tof peeks the newest thermal
frame the moment its own frame is ready (before its 123 ms read, as
fused_stream reads the AMG first). `i2c_bus` now records, per device, how
long each transfer waited for the mutex; the monitor prints and resets it.

**On the board** (two runs, 40 s and 30 s, identical numbers):

- AMG8833 found at 0x69 first try; ToF init 7852 ms, read 122–123 ms, 35–43
  valid zones: same as 3a, the second task cost the ToF nothing.
- Thermal: 25.5–30.0 C across the frame, die 32.4 C. Paired frames 4–63 ms
  old when the ToF frame is ready.
- Stacks: tof 198/512, thermal 102/256, monitor 38/256. Heap 27,288 B free
  (3a: 28,656; the difference is thermal's TCB + stack + the mailbox).
  117.6 KB flash, 40.4 KB RAM.
- Bus waits per 5 s: **tof ~350 transfers, ~51 waited, longest 9–10 ms**.
  **thermal ~102 transfers, 0 waited.**
- Thermal frames: longest gap **187 ms** (ideal 100) in steady state, and
  **7325 ms** during the ToF's firmware download: no thermal frames at all
  for 7 s. ~2.2 periods a second start late.

### The finding: with polled I2C, the cost is starvation, not contention

The thermal task never waits for the mutex, yet loses most of a period on
every ToF frame. The reason is the polled transfer: during its 123 ms read
the tof task does not block, it spins, and at priority 3 it keeps the CPU.
Thermal (priority 2) is Ready but never runs, so it never gets as far as
asking for the bus. The lock is not what keeps it out; the scheduler is.
The 7 s gap at start-up is the same thing, for the 84 KB download.

The other direction shows the mutex working as designed. When tof wakes
from its 5 ms poll delay while thermal is mid-transfer (12 ms), tof
preempts it, finds the mutex taken and blocks; priority inheritance lifts
thermal to 3 until it gives the mutex back. tof's longest wait, 9–10 ms,
is bounded by one thermal transfer, which is what inheritance promises.

Prediction for 3c (interrupt-driven I2C): tof will BLOCK during its read,
so thermal will run, reach the mutex, and wait. The cost should move from
"thermal gap 187 ms, 0 mutex waits" to "thermal mutex waits up to ~123 ms"
with the CPU free in between. The bus is just as busy; the CPU is not. The
gap may not shrink at all: 100 kHz and 1.4 KB per ToF frame set the floor.

Small things: `rtt_print_hex` prints its own `0x` and 8 digits (the first
run printed `0x0x00000069`). `cc` in this shell is an alias for cargo; use
`gcc` for host builds.

## Step 3c — interrupt-driven I2C with task notifications (2026-12-07)

`i2c_bus.c` now starts each transfer with `HAL_I2C_Mem_Read_IT` /
`Mem_Write_IT` and blocks the calling task in `ulTaskNotifyTake`. The HAL's
completion callbacks (`MemRxCplt`, `MemTxCplt`, `Error`, `AbortCplt`) run in
the I2C1 interrupt and call `vTaskNotifyGiveFromISR` + `portYIELD_FROM_ISR`.
I2C1_EV and I2C1_ER at NVIC priority 6. A transfer that never completes
times out (same length-scaled timeout as before), disables the IRQs and
re-initialises the peripheral; a stale notification is cleared before each
start. The NACK path is exercised on every boot: the AMG probe tries 0x68
first.

Measurement: FreeRTOS run-time stats on (`runtime_stats.c`, TIM2 free-running
at 1 MHz), plus the I2C handlers timed with DWT CYCCNT, because the kernel
charges ISR time to whichever task was interrupted. `-DI2C_POLLED=ON` builds
the 3b polled transfers from the same source, so both were run back to back:

| per 5 s, steady state | polled (3b) | interrupt (3c) |
|---|---|---|
| tof CPU | 67% | 0.1% |
| thermal CPU | 11.5% | 0.0% |
| idle | 21% | 99.7% |
| I2C ISR | — | 0.5% (~9,500 IRQs/s, avg 90 cycles) |
| thermal mutex waits | 0 of ~102, longest 0 ms | ~60 of ~102, **longest 124 ms** |
| tof mutex waits | ~51 of ~350, longest 9–10 ms | same |
| thermal longest frame gap | 187 ms | **187 ms** |
| ToF read / frame interval | 123 ms / 195–200 ms | same |
| start-up | thermal starved 7.3 s | thermal waits 7.2 s on the mutex |

Flash 122.4 KB (polled build 118.6), RAM 40.5 KB. ToF init 7853 ms, valid
zones 35–42, both sensors' data unchanged.

**The step 3b prediction held exactly.** The CPU went from ~79% busy to
~0.6% (counting the ISR), and the thermal task's lost time moved from
"starved, never asks for the bus" to "blocked on the mutex for up to 124 ms"
— one ToF frame read. The frame gap did not move at all: 187 ms in both.
The CPU was never the bottleneck; the bus is. 100 kHz and ~1.4 KB per ToF
frame make a 123 ms transfer whoever is waiting, and how the waiting is done
only decides whether the CPU is free meanwhile. The freed ~79% is what A4's
inference (8.2 ms per frame in the Rust build) and telemetry will use.

The ways to shrink the gap itself are bus-side, and out of scope: 400 kHz
(both sensors support it; untested on this wiring), or a smaller ToF result
set (the ULD can drop fields it sends). Noted for Gate 6, not done.

The ISR cost: ~9,500 interrupts a second (one per byte, plus reloads every
255 bytes) at ~90 cycles each, ~0.5% of the CPU. DMA would remove even that;
not worth it at this rate. (90 cycles is the handler only: exception entry
and exit add roughly 12 cycles each on the M33.)

**The priority rule, tested.** Built with `-DCMAKE_C_FLAGS=-DI2C_IRQ_PRIORITY=2u`
(more urgent than configMAX_SYSCALL_INTERRUPT_PRIORITY 5): the first
completion's `vTaskNotifyGiveFromISR` fails
`configASSERT(ucCurrentPriority >= ucMaxSysCallPriority)` in
`vPortValidateInterruptPriority` (port.c:2171), and the assert handler halts
with the file and line printed. Without configASSERT this would be a
corrupted ready list some time later, nowhere near the cause.
