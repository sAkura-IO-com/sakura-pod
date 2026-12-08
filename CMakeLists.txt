# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

# ---------------------------------------------------------------------------
# External source dependencies
# ---------------------------------------------------------------------------
# These are separate repositories checked out alongside sakura-pod (siblings by
# default). Override with environment variables if they live elsewhere:
#
#   export PICO_FIDO_DIR=/path/to/pico-fido
#   export LVGL_PINYIN_IME_DIR=/path/to/lvgl_pinyin_ime
#
# Default layout (reproducible from a fresh clone of all three):
#   <parent>/sakura-pod
#   <parent>/pico-fido
#   <parent>/lvgl_pinyin_ime
# ---------------------------------------------------------------------------

set(_default_parent "${CMAKE_CURRENT_LIST_DIR}/..")

if(NOT DEFINED PICO_FIDO_DIR AND DEFINED ENV{PICO_FIDO_DIR})
    set(PICO_FIDO_DIR "$ENV{PICO_FIDO_DIR}")
endif()
if(NOT DEFINED PICO_FIDO_DIR)
    set(PICO_FIDO_DIR "${_default_parent}/pico-fido")
endif()

if(NOT DEFINED LVGL_PINYIN_IME_DIR AND DEFINED ENV{LVGL_PINYIN_IME_DIR})
    set(LVGL_PINYIN_IME_DIR "$ENV{LVGL_PINYIN_IME_DIR}")
endif()
if(NOT DEFINED LVGL_PINYIN_IME_DIR)
    set(LVGL_PINYIN_IME_DIR "${_default_parent}/lvgl_pinyin_ime")
endif()

if(NOT EXISTS "${PICO_FIDO_DIR}/embed.cmake")
    message(FATAL_ERROR
        "pico-fido not found at ${PICO_FIDO_DIR}.\n"
        "Clone https://github.com/sAkura-IO-com/pico-fido-idf-6.1.git next to "
        "sakura-pod, or set PICO_FIDO_DIR to its location.")
endif()
if(NOT EXISTS "${LVGL_PINYIN_IME_DIR}/CMakeLists.txt")
    message(FATAL_ERROR
        "lvgl_pinyin_ime not found at ${LVGL_PINYIN_IME_DIR}.\n"
        "Clone https://github.com/VanillaNahida/lvgl_pinyin_ime next to "
        "sakura-pod, or set LVGL_PINYIN_IME_DIR to its location.")
endif()

set(EXTRA_COMPONENT_DIRS
    "${LVGL_PINYIN_IME_DIR}"
    "${LVGL_PINYIN_IME_DIR}/src/third_party/libgooglepinyin"
)

# ---------------------------------------------------------------------------
# zorxx/neopixel 1.0.10 declares only REQUIRES "driver" but includes
# driver/i2s_std.h, which in ESP-IDF 6.x lives in the separate esp_driver_i2s
# component. The managed component is re-extracted on a clean clone, so patch
# its CMakeLists at configure time (idempotent, before component registration).
# ---------------------------------------------------------------------------
set(_neopixel_cmake "${CMAKE_CURRENT_LIST_DIR}/managed_components/zorxx__neopixel/CMakeLists.txt")
if(EXISTS "${_neopixel_cmake}")
    file(READ "${_neopixel_cmake}" _neopixel_content)
    if(_neopixel_content MATCHES "REQUIRES \"driver\"\\)" AND
       NOT _neopixel_content MATCHES "esp_driver_i2s")
        string(REPLACE "\"driver\")" "\"driver\" \"esp_driver_i2s\")"
               _neopixel_content "${_neopixel_content}")
        file(WRITE "${_neopixel_cmake}" "${_neopixel_content}")
        message(STATUS "patched zorxx__neopixel: +esp_driver_i2s")
    endif()
endif()

# Pico Keys / FIDO stack, embedded as components (adds its own
# EXTRA_COMPONENT_DIRS; does not define app_main).
include("${PICO_FIDO_DIR}/embed.cmake")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(sakura-pod)
