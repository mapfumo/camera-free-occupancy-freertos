# freertos-u585 — Occupancy firmware in C on FreeRTOS

**Status: A3 done (step 3c) — VL53L5CX + AMG8833 as two FreeRTOS tasks on interrupt-driven I2C, running on the board (CPU 79% busy polled, 0.6% interrupt-driven). A4 (inference + telemetry) next.**

The occupancy firmware from
**[camera-free-occupancy](https://github.com/mapfumo/camera-free-occupancy)**
(Rust, Embassy), built a second time in C on FreeRTOS, so the two can be
measured against each other on identical hardware doing an identical job.

| | Rust version | This repo |
|---|---|---|
| Language / runtime | Rust, Embassy async | C, FreeRTOS (native API) |
| Vendor layer | `embassy-stm32` | ST HAL |
| Board, sensors, model | B-U585I-IOT02A, VL53L5CX + AMG8833, same model | same |
| Code to compare against | [`firmware/`](https://github.com/mapfumo/camera-free-occupancy/tree/main/firmware) | `src/` |

The clock setup is the first direct pair:
[`clock.rs`](https://github.com/mapfumo/camera-free-occupancy/blob/main/firmware/src/clock.rs)
there, [`src/clock.c`](src/clock.c) here.

The point is not the API — that is a weekend's reading. It is the failure modes
Embassy never exposes you to: per-task stack sizing and high-water marks,
priority inversion, `configMAX_SYSCALL_INTERRUPT_PRIORITY` and the NVIC
priority footgun, the `...FromISR` discipline, and static allocation.

---

## Build and run

```bash
cmake -B build -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake
cmake --build build
probe-rs run --chip STM32U585AIIx build/freertos-u585.elf
```

With more than one ST-LINK plugged in, add `--probe <VID:PID:serial>`
(from `probe-rs list`).

Expected:

```
freertos-u585 - step 2a: ST HAL, 160 MHz, no RTOS yet
  SystemCoreClock: 160000000 Hz
  expect one tick line per 500 ms; LEDs alternate at 1 Hz

tick 0  at 0 ms
tick 1  at 501 ms
```

…and the two user LEDs alternating. Step 1, the same blinky with raw
register writes, is commit `34a3213`: `git diff 34a3213 -- src/main.c`
shows what the HAL replaced.

Needs `arm-none-eabi-gcc` (tested on 13.2), `cmake` ≥ 3.20, and `probe-rs` —
the same flashing tool the Rust side uses.

---

## Rules

**Native FreeRTOS API only — no CMSIS-RTOS2.** CubeMX offers the wrapper by
default; decline it. It hides exactly what this project exists to learn.
Write `xTaskCreate`, `xQueueSend`, `xSemaphoreTake` directly.

Port: `ARM_CM33_NTZ` (non-TrustZone). TrustZone is a dimension we don't need.

## Scope limit

Far enough for an honest comparison — sensors in, inference running,
telemetry out. **Not** the BACnet integration, **not** the multi-day
validation run. Those live in the flagship.

## What gets measured (Gate 6 / A4)

Binary size · static and peak RAM · inference latency · jitter on the 1–2 s
cadence · behaviour under a stalled I2C transaction. Numbers, not impressions.

---

## Deliberate choices

**CMake, not STM32CubeIDE.** CubeIDE generates a project that is hard to reason
about and hard to build anywhere else. This is a page of compiler flags that
each say what they mean, and it builds from a terminal like everything else in
the programme.

**probe-rs, not ST-LINK utilities or OpenOCD.** Reusing the tool already in
daily use for the Rust firmware removes an axis of difference between the two
implementations. When they are compared at Gate 6, the flashing and logging
paths being identical means any difference observed is a real one.

**No HAL yet.** The roadmap is explicit that the C toolchain is the real cost
of this satellite, and that ST's HAL is arguably a larger unfamiliar thing than
FreeRTOS itself. So they arrive one at a time. Step 1 answers one question —
can we compile, link, flash and observe C on this board — and every line is
ours or CMSIS, so a failure has nowhere to hide. The HAL is next, and its value
will be visible by contrast: you cannot appreciate what a layer saves you until
you have written the thing it replaces.

**RTT written by hand, not SEGGER's.** SEGGER's implementation is licensed for
use with their J-Link probes; this board has an on-board ST-LINK. Rather than
argue about the terms, `src/rtt.c` is an independent implementation of the same
wire format — about eighty lines of ring buffer. Understanding it is cheaper
than trusting it, which is rather the point of this repo.

---

## Layout

```
CMakeLists.txt                 build definition
cmake/arm-none-eabi.cmake      toolchain file: build for bare metal, not the host
src/
  main.c                       LED blink + RTT, direct register access
  rtt.c / rtt.h                hand-written RTT output
vendor/
  cmsis_core/                  ARM CMSIS core headers
  cmsis_device_u5/             ST device headers, startup, linker script
```

Nothing under `vendor/` is modified — both are upstream drops, so updating
means replacing a directory.

---

## Progress

- [x] **Step 1 — plain C builds, flashes and prints.** No RTOS, no HAL.
- [ ] Step 2 — ST HAL in the build, the same blink through it, for the contrast
- [ ] Step 3 — FreeRTOS: blinky, two tasks, a queue, a semaphore
- [ ] Step 4 — the VL53L5CX ULD under FreeRTOS, no Rust in the loop
- [ ] Step 5 — both sensors, task decomposition settled
- [ ] Step 6 — measured against the Rust build

See `NOTES.md` for what was learned along the way, `TODO.md` for what is next.
