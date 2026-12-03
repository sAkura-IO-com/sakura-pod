# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

# 拼音输入法组件（本地离线 clone，避免组件管理器联网）。
# 该组件根目录是 component，需把 vendored libgooglepinyin 一并作为组件加入。
set(EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/../lvgl_pinyin_ime"
    "${CMAKE_CURRENT_LIST_DIR}/../lvgl_pinyin_ime/src/third_party/libgooglepinyin")
# 系统词典放独立 dict 分区，不内嵌进 app（否则 app 超 4MB）。
set(LV_PINYIN_IME_EMBED_DICT OFF CACHE BOOL "Do not embed dict_pinyin.dat into app" FORCE)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(sakura-pod)
