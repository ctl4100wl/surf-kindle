# CMake cross-compilation toolchain for Kindle Paperwhite 5 (5.16.3 - 5.19.x, armhf / Cortex-A53)
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR arm)

set(CMAKE_C_COMPILER arm-linux-gnueabihf-gcc)
set(CMAKE_CXX_COMPILER arm-linux-gnueabihf-g++)
set(CMAKE_AR arm-linux-gnueabihf-ar)
set(CMAKE_STRIP arm-linux-gnueabihf-strip)

# Tuned specifically for PW5 MT8110 (2x Cortex-A53 @ 1GHz, NEON-v8, hard-float)
set(KINDLE_ARMHF_FLAGS "-mcpu=cortex-a53 -mfpu=neon-fp-armv8 -mfloat-abi=hard -O3 -pipe")
set(CMAKE_C_FLAGS_INIT "${KINDLE_ARMHF_FLAGS}")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-Wl,--as-needed")

set(CMAKE_FIND_ROOT_PATH /opt/kindle-sysroot /usr/arm-linux-gnueabihf)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
