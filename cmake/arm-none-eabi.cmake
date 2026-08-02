# CMake toolchain file for bare-metal ARM.
#
# Tells CMake it is building for a machine with no operating system, using
# arm-none-eabi-gcc rather than the host compiler.
#
# Used with:  cmake -B build -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake

# "Generic" is CMake's term for a target with no OS. Without it, CMake assumes
# it can run what it builds — and every compiler test fails, because the host
# cannot execute ARM binaries.
set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR arm)

set(CMAKE_C_COMPILER   arm-none-eabi-gcc)
set(CMAKE_ASM_COMPILER arm-none-eabi-gcc)
set(CMAKE_CXX_COMPILER arm-none-eabi-g++)
set(CMAKE_OBJCOPY      arm-none-eabi-objcopy CACHE FILEPATH "objcopy")
set(CMAKE_SIZE         arm-none-eabi-size    CACHE FILEPATH "size")

# CMake normally verifies a compiler by building and *running* a small program.
# Nothing here can run on the host, so verify by linking a static library
# instead — which does not need to execute anything.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# Look for programs on the host, but never search the host's system
# directories for headers or libraries — /usr/include belongs to the host's
# libc and would be actively wrong here.
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM BEFORE)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
