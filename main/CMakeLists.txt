idf_component_register(
    SRCS 
        "main.cpp"
        "core/hardware/display.c"
        "core/hardware/touch.c"
        "core/net/net_infra.c"
        "core/ui/lvgl_port.c"
        "core/ui/lvgl_ppa_accel.c"
        "core/ui/lvgl_mem.c"
    INCLUDE_DIRS 
        "."
    REQUIRES 
        esp_psram
        esp_timer
        esp_lcd
        esp_driver_gpio
        esp_driver_i2c
        esp_driver_ppa
        esp_mm
        driver
        esp_lcd_touch
        esp_lcd_touch_cst820
        esp_lcd_qspi_amoled
        esp_wifi
        esp_netif
        esp_event
        nvs_flash
        bt
)

# CUSTOM 分配器链接顺序修正（搬自上游）：链接顺序是 liblvgl → libmain → liblvgl，
# 第一遍扫 libmain 时 lv_malloc_core 还不是未定义符号，lvgl_mem.o 不会被拉入，
# 第二遍 liblvgl 才产生该未定义符号但已不回看 libmain → undefined reference。
# -u 提前把符号标为未定义，强制扫 libmain 时拉入 lvgl_mem.o。
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,-u,lv_malloc_core")

# LVGL perf monitor 的 CPU% 取 idle 钩子：IDF FreeRTOS 未接 LVGL 的 trace 钩子，
# 默认 lv_os_get_idle_percent 恒 0（CPU 恒 100%）。把宏指到 lvgl_port.c 里
# 基于 IDLE 任务 run-time 计数器的真实实现。
idf_component_get_property(_lvgl_lib lvgl__lvgl COMPONENT_LIB)
target_compile_definitions(${_lvgl_lib} PRIVATE LV_SYSMON_GET_IDLE=lvgl_port_idle_percent)

# ============================================================================
# 构建期补丁：lvgl_fast_mem_decl（搬自上游 patches/ 机制）
# ----------------------------------------------------------------------------
# LVGL 9.5 的 lv_color.h / lv_color_op.h / lv_math.h 里有 3 处函数**声明**带
# LV_ATTRIBUTE_FAST_MEM，而 .c 里的定义也带——开 CONFIG_LV_ATTRIBUTE_FAST_MEM_
# USE_IRAM=y 后两处展开成不同编号的 .iram1.N section，GCC 报
# "ignoring attribute 'section' because it conflicts"，-Werror 下编译失败。
# 上游补丁把这 3 处声明上的属性注释掉（定义保留，函数仍进 IRAM）。
# 托管组件会被组件管理器重新解包覆盖，所以每次配置时比对并回写。
# ⚠ 内层文件清单用逗号分隔（分号会被 CMake list 语义拆开），"|" 分层。
# ⚠ 换行符归一化后再比较/回写，避免 CRLF 差异导致每次配置都全量重编 lvgl。
# ============================================================================
set(_patch_sets
    "lvgl_fast_mem_decl|managed_components/lvgl__lvgl|src/misc/lv_color.h,src/misc/lv_color_op.h,src/misc/lv_math.h")

foreach(_set ${_patch_sets})
    string(REPLACE "|" ";" _set_parts "${_set}")
    list(GET _set_parts 0 _set_name)
    list(GET _set_parts 1 _set_component)
    list(GET _set_parts 2 _set_files)
    string(REPLACE "," ";" _set_files "${_set_files}")
    set(_root "${CMAKE_CURRENT_SOURCE_DIR}/../patches/${_set_name}")
    set(_patched 0)
    foreach(_rel ${_set_files})
        set(_src "${_root}/${_rel}")
        set(_dst "${CMAKE_CURRENT_SOURCE_DIR}/../${_set_component}/${_rel}")
        if(NOT EXISTS "${_src}")
            message(WARNING "补丁源文件缺失，跳过：${_src}")
        elseif(NOT EXISTS "${_dst}")
            message(WARNING "补丁目标不存在，跳过（组件版本可能已变）：${_dst}")
        else()
            file(READ "${_src}" _src_content)
            file(READ "${_dst}" _dst_content)
            string(REPLACE "\r" "" _src_norm "${_src_content}")
            string(REPLACE "\r" "" _dst_norm "${_dst_content}")
            if(NOT _src_norm STREQUAL _dst_norm)
                file(WRITE "${_dst}" "${_src_norm}")
                math(EXPR _patched "${_patched} + 1")
            endif()
        endif()
    endforeach()
    if(_patched GREATER 0)
        message(STATUS "构建期补丁：已回写 ${_patched} 个文件（${_set_name}）")
    else()
        message(STATUS "构建期补丁：已是最新，无需回写（${_set_name}）")
    endif()
endforeach()
