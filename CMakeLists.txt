# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

set(EXTRA_COMPONENT_DIRS
    "/home/sakura/lvgl_pinyin_ime"
    "/home/sakura/lvgl_pinyin_ime/src/third_party/libgooglepinyin"
)

# Pico Keys / FIDO stack, embedded as components (adds its own
# EXTRA_COMPONENT_DIRS; does not define app_main).
include("/home/sakura/pico-fido/embed.cmake")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(sakura-pod)
