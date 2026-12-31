# freertos-u585 — the C/FreeRTOS counterpart to the Rust firmware in coworkos.
#
# Build:
#   cmake -B build -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake
#   cmake --build build
#
# Flash and watch RTT output:
#   probe-rs run --chip STM32U585AIIx build/freertos-u585.elf
#
# CMake rather than STM32CubeIDE on purpose. CubeIDE generates a project you
# then cannot easily reason about or build on a machine without it; this is
# eleven lines of compiler flags that say exactly what they mean, and it builds
# from a terminal like everything else in this programme.

cmake_minimum_required(VERSION 3.20)

project(freertos-u585 LANGUAGES C ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# ---------------------------------------------------------------------------
# Target architecture
# ---------------------------------------------------------------------------
#
# These flags must match between every object *and* the linker, or the result
# is a link error at best and a silently wrong calling convention at worst.
#
#   cortex-m33      the core in the STM32U585
#   thumb           the only instruction set these parts execute
#   fpv5-sp-d16     the single-precision FPU the M33 carries
#   float-abi=hard  pass floats in FPU registers, not integer ones
#
# The Rust side of this project targets `thumbv8m.main-none-eabihf`, which
# describes the same machine — the trailing `hf` is this same hard-float
# decision, spelled differently.
set(CPU_FLAGS
    -mcpu=cortex-m33
    -mthumb
    -mfpu=fpv5-sp-d16
    -mfloat-abi=hard
)

# Gate 6 measures at -Os, matching coworkos's release profile (opt-level
# "s"): cmake -B build-os -DOPT_FLAG=-Os. The model is -O2 either way.
set(OPT_FLAG "-Og" CACHE STRING "Optimisation flag for our code, HAL, kernel and ULD")

add_compile_options(
    ${CPU_FLAGS}
    -Wall
    -Wextra
    # Warnings that catch real embedded mistakes:
    -Wshadow            # a local quietly hiding an outer variable
    -Wdouble-promotion  # a stray double, which on an SP-only FPU is software
    -Wundef             # #if on a macro that was never defined
    ${OPT_FLAG}         # -Og by default: optimised, still steppable in a debugger
    -g3
    -ffunction-sections # each function in its own section, so the linker...
    -fdata-sections     # ...can discard whatever is never called
    -fno-common         # tentative definitions become errors, not merged symbols
)

add_link_options(
    ${CPU_FLAGS}
    -T${CMAKE_CURRENT_SOURCE_DIR}/vendor/cmsis_device_u5/linker/STM32U585xx_FLASH.ld
    --specs=nano.specs   # the small newlib, without full printf machinery
    --specs=nosys.specs  # stub out file/process syscalls that cannot exist here
    -Wl,--gc-sections    # drop the unused sections the flags above created
    -Wl,-Map=${CMAKE_BINARY_DIR}/${PROJECT_NAME}.map
    -Wl,--print-memory-usage
)

# ---------------------------------------------------------------------------
# ST HAL (vendor/stm32u5xx_hal_driver, v1.6.3)
# ---------------------------------------------------------------------------
#
# Its own static library so its warnings can be silenced without relaxing
# ours: these are ST's warnings to fix, not this project's, and a wall of them
# would hide the ones that matter. Only the modules enabled in
# src/stm32u5xx_hal_conf.h are compiled; add a module there *and* here.

set(HAL_DIR ${CMAKE_CURRENT_SOURCE_DIR}/vendor/stm32u5xx_hal_driver)
add_library(stm32_hal STATIC
    ${HAL_DIR}/Src/stm32u5xx_hal.c
    ${HAL_DIR}/Src/stm32u5xx_hal_cortex.c
    ${HAL_DIR}/Src/stm32u5xx_hal_rcc.c
    ${HAL_DIR}/Src/stm32u5xx_hal_rcc_ex.c
    ${HAL_DIR}/Src/stm32u5xx_hal_pwr.c
    ${HAL_DIR}/Src/stm32u5xx_hal_pwr_ex.c
    ${HAL_DIR}/Src/stm32u5xx_hal_flash.c
    ${HAL_DIR}/Src/stm32u5xx_hal_flash_ex.c
    ${HAL_DIR}/Src/stm32u5xx_hal_gpio.c
    ${HAL_DIR}/Src/stm32u5xx_hal_icache.c
    ${HAL_DIR}/Src/stm32u5xx_hal_exti.c
    ${HAL_DIR}/Src/stm32u5xx_hal_dma.c
    ${HAL_DIR}/Src/stm32u5xx_hal_dma_ex.c
    ${HAL_DIR}/Src/stm32u5xx_hal_tim.c
    ${HAL_DIR}/Src/stm32u5xx_hal_tim_ex.c
    ${HAL_DIR}/Src/stm32u5xx_hal_i2c.c
    ${HAL_DIR}/Src/stm32u5xx_hal_i2c_ex.c
    ${HAL_DIR}/Src/stm32u5xx_hal_uart.c     # A4: the occupancy line
    ${HAL_DIR}/Src/stm32u5xx_hal_uart_ex.c
)
target_include_directories(stm32_hal PUBLIC
    src                      # stm32u5xx_hal_conf.h lives with our code
    ${HAL_DIR}/Inc
    vendor/cmsis_core
    vendor/cmsis_device_u5/Include
)
# USE_HAL_DRIVER makes stm32u5xx.h pull in the HAL; PUBLIC so our code sees
# the same definitions the library was built with.
target_compile_definitions(stm32_hal PUBLIC STM32U585xx USE_HAL_DRIVER)
target_compile_options(stm32_hal PRIVATE -w)

# ---------------------------------------------------------------------------
# FreeRTOS kernel (vendor/freertos_kernel, V11.3.3)
# ---------------------------------------------------------------------------
#
# Its own library, held to this project's warnings (unlike the HAL). The
# kernel's .c files include FreeRTOSConfig.h from src/, and the port's
# #error guards check it at compile time.

set(RTOS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/vendor/freertos_kernel)
set(RTOS_PORT ${RTOS_DIR}/portable/GCC/ARM_CM33_NTZ/non_secure)
add_library(freertos_kernel STATIC
    ${RTOS_DIR}/tasks.c
    ${RTOS_DIR}/queue.c
    ${RTOS_DIR}/list.c
    ${RTOS_DIR}/timers.c
    ${RTOS_DIR}/event_groups.c
    ${RTOS_DIR}/stream_buffer.c
    ${RTOS_PORT}/port.c
    ${RTOS_PORT}/portasm.c
    ${RTOS_DIR}/portable/MemMang/heap_4.c
)
target_include_directories(freertos_kernel PUBLIC
    src                      # FreeRTOSConfig.h
    ${RTOS_DIR}/include
    ${RTOS_PORT}
)

# ---------------------------------------------------------------------------
# VL53L5CX ULD (vendor/vl53l5cx, 2.0.0): ST's portable sensor driver
# ---------------------------------------------------------------------------
#
# The same copy the Rust firmware links. Like the HAL, compiled with its
# warnings off (ST's code); the platform layer it calls into is ours,
# src/vl53l5cx_platform.c, and is held to the strict flags.

set(ULD_DIR ${CMAKE_CURRENT_SOURCE_DIR}/vendor/vl53l5cx)
add_library(vl53l5cx_uld STATIC ${ULD_DIR}/src/vl53l5cx_api.c)
target_include_directories(vl53l5cx_uld PUBLIC ${ULD_DIR}/inc ${ULD_DIR}/platform)
target_compile_options(vl53l5cx_uld PRIVATE -w)

# ---------------------------------------------------------------------------
# Sources
# ---------------------------------------------------------------------------

# --- The occupancy CNN (A4) ------------------------------------------------
# The same ST Edge AI generated C as coworkos (vendor/ai_model/README.md),
# plus ST's prebuilt Cortex-M33 runtime from the ST Edge AI install. -O2 for
# the model as coworkos's build.rs compiles it, whatever the rest is built at,
# so inference time compares like with like.
set(STEDGEAI_DIR "/opt/ST/STEdgeAI/4.0" CACHE PATH "ST Edge AI Core install")
set(STAI_RUNTIME ${STEDGEAI_DIR}/Middlewares/ST/AI/Lib/GCC/ARMCortexM33/NetworkRuntime1201_CM33_GCC.a)
if(NOT EXISTS ${STAI_RUNTIME})
    message(FATAL_ERROR "ST Edge AI runtime not found at ${STAI_RUNTIME}; set STEDGEAI_DIR")
endif()
add_library(occupancy_model STATIC
    vendor/ai_model/occupancy.c
    vendor/ai_model/occupancy_data.c
)
target_include_directories(occupancy_model PUBLIC
    vendor/ai_model
    ${STEDGEAI_DIR}/Middlewares/ST/AI/Inc
)
target_compile_options(occupancy_model PRIVATE -w -O2)
target_link_libraries(occupancy_model PUBLIC ${STAI_RUNTIME} m)

add_executable(${PROJECT_NAME}
    src/main.c
    src/encode.c
    src/debounce.c
    src/model.c
    src/telemetry.c
    src/telemetry_format.c
    src/clock.c
    src/hal_timebase_tim6.c
    src/i2c_bus.c
    src/vl53l5cx_platform.c
    src/amg8833.c
    src/runtime_stats.c
    src/rtt.c
    vendor/cmsis_device_u5/Source/system_stm32u5xx.c
    vendor/cmsis_device_u5/Source/startup_stm32u585xx.s
)

# Include paths and STM32U585xx (which selects this exact part's register
# definitions out of the family header) come from stm32_hal, PUBLIC.
target_link_libraries(${PROJECT_NAME} PRIVATE stm32_hal freertos_kernel vl53l5cx_uld occupancy_model)

# Step 3c made I2C interrupt-driven. -DI2C_POLLED=ON builds the step 3b
# polled transfers instead, so the two can be measured on the same code:
#   cmake -B build-polled -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake -DI2C_POLLED=ON
#   cmake --build build-polled
option(I2C_POLLED "Polled (blocking) I2C transfers, as in step 3b" OFF)
if(I2C_POLLED)
    target_compile_definitions(${PROJECT_NAME} PRIVATE I2C_POLLED=1)
endif()

set_target_properties(${PROJECT_NAME} PROPERTIES OUTPUT_NAME "${PROJECT_NAME}" SUFFIX ".elf")

# ---------------------------------------------------------------------------
# Post-build
# ---------------------------------------------------------------------------
#
# probe-rs flashes the ELF directly, so .bin and .hex are not needed for the
# normal workflow — they are here because other tools (ST-LINK utilities, a
# bootloader) want them, and generating them costs nothing.

add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
    COMMAND ${CMAKE_SIZE} $<TARGET_FILE:${PROJECT_NAME}>
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${PROJECT_NAME}> ${PROJECT_NAME}.bin
    COMMAND ${CMAKE_OBJCOPY} -O ihex   $<TARGET_FILE:${PROJECT_NAME}> ${PROJECT_NAME}.hex
    COMMENT "Size, and .bin/.hex alongside the .elf"
)
