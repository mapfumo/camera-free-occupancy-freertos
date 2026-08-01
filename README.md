# freertos-u585 — Occupancy firmware in C on FreeRTOS

Satellite A of the [six-month plan](../plan/SIX_MONTH_ROADMAP.md).
**Months 1–4. Not yet started.**

The same occupancy firmware as `../coworkos/`, built a second time in C on
FreeRTOS, so the two concurrency models can be measured against each other on
identical hardware doing an identical job.

## Rules

**Native FreeRTOS API only — no CMSIS-RTOS2.** CubeMX offers the wrapper by
default; decline it. It hides exactly what this project exists to learn.
Write `xTaskCreate`, `xQueueSend`, `xSemaphoreTake` directly.

Port: `ARM_CM33_NTZ` (non-TrustZone). TrustZone is a dimension we don't need.

## Scope limit

Far enough for an honest comparison — sensors in, inference running,
telemetry out. **Not** the BACnet integration, **not** the multi-day
validation run. Those live in the flagship.

## What gets measured (month 4)

Binary size · static and peak RAM · inference latency · jitter on the 1–2 s
cadence · behaviour under a stalled I2C transaction. Numbers, not impressions.

## Target

B-U585I-IOT02A (STM32U585, Cortex-M33). ST HAL + `arm-none-eabi-gcc`.
SEGGER RTT for output — set it up before writing anything else, so you are
not debugging blind.
