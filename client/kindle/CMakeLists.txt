cmake_minimum_required(VERSION 3.16)
project(surf-kindle-pw5 C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

option(SURF_HEADLESS "Build without FBInk/evdev (for desktop syntax/protocol checks)" OFF)

# 1. Vendored seg6/surf C99 client core (100% upstream protocol & state machine)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../core ${CMAKE_CURRENT_BINARY_DIR}/surf_core)

# 2. External libraries (FBInk, OpenSSL, FFmpeg libavcodec + libavutil)
find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(AVCODEC REQUIRED IMPORTED_TARGET libavcodec libavutil)

if(NOT SURF_HEADLESS)
    find_path(FBINK_INCLUDE_DIR fbink.h PATHS /opt/kindle-sysroot/include /usr/local/include /usr/include)
    find_library(FBINK_LIBRARY NAMES fbink libfbink.a PATHS /opt/kindle-sysroot/lib /usr/local/lib /usr/lib)
    if(NOT FBINK_INCLUDE_DIR OR NOT FBINK_LIBRARY)
        message(FATAL_ERROR "FBInk headers/library not found. Set FBINK_INCLUDE_DIR and FBINK_LIBRARY.")
    endif()
endif()

add_executable(surf-kindle
    src/main.c
    src/config.c
    src/crypto.c
    src/net.c
    src/decoder.c
    src/display.c
    src/input.c
    src/chrome_ui.c
    src/svkbd_bridge.c
)

target_include_directories(surf-kindle PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/../core/include
)

target_compile_definitions(surf-kindle PRIVATE _GNU_SOURCE)
target_compile_options(surf-kindle PRIVATE -Wall -Wextra -Wno-unused-parameter)

if(SURF_HEADLESS)
    target_compile_definitions(surf-kindle PRIVATE SURF_HEADLESS=1)
else()
    target_compile_definitions(surf-kindle PRIVATE FBINK_FOR_KINDLE=1)
    target_include_directories(surf-kindle PRIVATE ${FBINK_INCLUDE_DIR})
    target_link_libraries(surf-kindle PRIVATE ${FBINK_LIBRARY})
endif()

target_link_libraries(surf-kindle PRIVATE
    surf_core
    OpenSSL::SSL
    OpenSSL::Crypto
    PkgConfig::AVCODEC
    Threads::Threads
    dl
    rt
    m
)
