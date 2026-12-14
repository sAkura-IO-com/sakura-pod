idf_component_register(
    SRCS 
        "main.cpp"
        "core/diag/mem_log.c"
        "core/diag/audio_selftest.c"
        "core/diag/font_charset_dump.c"
        "core/diag/cover_stress.c"
        "core/hardware/display.c"
        "core/hardware/uext/uext_frame.c"
        "core/hardware/uext/uext_usb.c"
        "core/hardware/uext/uext_lcd.c"
        "core/hardware/uext/uext_screen.c"
        "core/hardware/touch.c"
        "core/hardware/rtc.c"
        "core/hardware/sd_card.c"
        "core/hardware/pldata.c"
        "core/hardware/power/axp2101.c"
        "core/hardware/power/battery.c"
        "core/hardware/power/boot_reason.c"
        "core/hardware/power/button_service.c"
        "core/hardware/audio/audio.c"
        "core/hardware/audio/cs43131.c"
        "core/hardware/audio/eq.c"
        "core/hardware/audio/mp3_player.c"
        "core/audio/audio_service.c"
        "core/audio/audio_mixer.c"
        "core/audio/audio_resampler.c"
        "core/audio_decoders/audio_codec_registry.c"
        "core/audio_decoders/wav_decoder.c"
        "core/audio_decoders/aac_decoder.c"
        "core/audio_decoders/mp4_demux.c"
        "core/audio_decoders/adts_parser.c"
        "core/audio_decoders/minimp3_impl.c"
        "core/audio_decoders/dr_flac_impl.c"
        "core/net/net_infra.c"
        "core/net/net_log.c"
        "core/storage/assets.c"
        "core/storage/config_store.c"
        "core/storage/fat_fast.c"
        "core/storage/fs_scan.c"
        "core/storage/playlist.c"
        "core/storage/playlist_builder.c"
        "core/storage/playlist_store.c"
        "core/player/player_controller.c"
        "core/player/shuffle_player.c"
        "core/music/tag_reader.c"
        "core/text/translit.c"
        "core/text/translit_han_data.c"
        "core/music/cover_art.c"
        "core/image/cover_jpeg.c"
        "core/image/default_cover.c"
        "core/utils/task_psram.c"
        "core/utils/deep_worker.c"
        "core/utils/power_service.c"
        "core/utils/key_handler.c"
        "core/utils/blind_op.c"
        "core/utils/sleep_timer.c"
        "core/utils/fake_shutdown.c"
        "core/api/pod_audio.c"
        "core/api/pod_config.c"
        "core/api/pod_fido.c"
        "core/api/pod_fs.c"
        "core/api/pod_power.c"
        "core/api/pod_time.c"
        "core/api/pod_ui.c"
        "core/ui/lvgl_port.c"
        "core/ui/lvgl_ppa_accel.c"
        "core/ui/lvgl_mem.c"
        "core/ui/ui_font.c"
        "core/ui/gradient_noise.c"
        "core/ui/fonts/ui_font_20.c"
        "core/ui/fonts/ui_font_24.c"
        "core/ui/fonts/ui_font_32.c"
        "core/ui/fonts/ui_font_display.c"
        "core/ui/fonts/ui_font_content_24.c"
        "core/ui/fonts/ui_font_content_20.c"
        "core/ui/ui_theme.c"
        "core/ui/ui_widget.c"
        "core/ui/ui_gesture.c"
        "core/ui/ui_page.c"
        "core/ui/ui_app.c"
        "core/ui/ui_toast.c"
        "core/ui/ui_input.c"
        "core/ui/ui_fido_prompt.c"
        "core/ui/ui_status_bar.c"
        "core/ui/charge_ui.c"
        "core/ui/ui_header.c"
        "core/ui/ui_vlist.c"
        "core/ui/ui_shell.c"
        "core/ui/ui_core.c"
        "core/ui/pages/page_control_center.c"
        "core/ui/pages/page_app_list.c"
        "core/ui/apps/app_settings.c"
        "core/ui/apps/app_about.c"
        "core/ui/apps/app_screen.c"
        "core/ui/apps/app_music.c"
        "core/ui/apps/app_wifi.c"
        "core/ui/apps/app_novel.c"
        "core/ui/apps/app_th08.c"
        "core/ui/apps/app_keys.c"
        "core/ui/apps/app_novel_reader.c"
        "core/net/legado_client.c"
        "core/storage/novel_cache.c"
        "core/apps/th08/esp_session.cpp"
        "core/apps/th08/esp_display.cpp"
        "core/apps/th08/esp_input.cpp"
    INCLUDE_DIRS 
        "."
    REQUIRES 
        esp_psram
        esp_timer
        esp_lcd
        lvgl_pinyin_ime
        pico-keys-sdk
        fido
        mbedtls4_compat
        tinycbor
        esp_tinyusb
        efuse
        esp_driver_gpio
        esp_driver_i2c
        esp_driver_i2s
        esp_driver_jpeg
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
        esp-dsp
        esp_partition
        fatfs
        vfs
        sdmmc
        esp_driver_sdmmc
        tremor
        esp_jpeg
        libhelix-aac
        esp_http_client
        mbedtls
        cjson
        th08
)

# CUSTOM 分配器链接顺序修正（搬自上游）：链接顺序是 liblvgl → libmain → liblvgl，
# 第一遍扫 libmain 时 lv_malloc_core 还不是未定义符号，lvgl_mem.o 不会被拉入，
# 第二遍 liblvgl 才产生该未定义符号但已不回看 libmain → undefined reference。
# -u 提前把符号标为未定义，强制扫 libmain 时拉入 lvgl_mem.o。
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,-u,lv_malloc_core")

# 副屏 USB：pico-keys-sdk 的 ccid.c / usb_descriptors.c 里定义了
# tud_vendor_rx_cb / tud_vendor_tx_cb / tud_vendor_control_xfer_cb 三个
# TinyUSB 类回调强符号，main 里不能再定义同名函数。这里给 pico 组件加
# 编译宏把它的实现改名成 picokeys_*，TinyUSB 内部对原始符号的调用就会
# 落到 main 里的强符号上（副屏模式下自己收帧，非副屏状态转发回 pico）。
idf_component_get_property(_picokeys_lib pico-keys-sdk COMPONENT_LIB)
if(TARGET ${_picokeys_lib})
    target_compile_definitions(${_picokeys_lib} PRIVATE
        tud_vendor_rx_cb=picokeys_vendor_rx_cb
        tud_vendor_tx_cb=picokeys_vendor_tx_cb
        tud_vendor_control_xfer_cb=picokeys_vendor_control_xfer_cb)
    message(STATUS "pico-keys-sdk: vendor 回调已改名，供副屏分流")
endif()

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

set_source_files_properties(
    "core/apps/th08/esp_session.cpp"
    "core/apps/th08/esp_display.cpp"
    "core/apps/th08/esp_input.cpp"
    PROPERTIES COMPILE_OPTIONS "-std=c++17;-fno-exceptions;-fno-rtti;-Wno-error;-DTH_ESP32=1;-DTH_NATIVE_PLATFORM=1;-DTH_ENABLE_THCRAP=1")

set_source_files_properties(
    "core/audio/audio_mixer.c"
    "core/audio/audio_resampler.c"
    PROPERTIES COMPILE_OPTIONS "-O2")

# 第三方解码库：单文件实现，关告警并固定 -O2
set_source_files_properties(
    "core/audio_decoders/audio_codec_registry.c"
    "core/audio_decoders/wav_decoder.c"
    "core/audio_decoders/aac_decoder.c"
    "core/audio_decoders/mp4_demux.c"
    "core/audio_decoders/adts_parser.c"
    "core/audio_decoders/minimp3_impl.c"
    "core/audio_decoders/dr_flac_impl.c"
    PROPERTIES COMPILE_OPTIONS "-O2;-fno-strict-aliasing;-w")

# 旧项目移植代码：路径拼接用 snprintf 故意允许截断，GCC 15 的
# -Wformat-truncation 在 IDF 默认 -Werror 下会误报。
set_source_files_properties(
    "core/player/player_controller.c"
    "core/storage/playlist.c"
    "core/storage/playlist_builder.c"
    "core/storage/playlist_store.c"
    "core/music/song_meta.c"
    "core/music/cover_art.c"
    "core/utils/deep_worker.c"
    "core/hardware/audio/mp3_player.c"
    "core/api/pod_fs.c"
    PROPERTIES COMPILE_OPTIONS "-Wno-error=format-truncation;-Wno-error=stringop-truncation")

# 从 ~/legado-js-web/.my-token 读取默认服务器与 Token（不写入源码）
# 可选：没有该文件时跳过，不影响构建。可用环境变量 LEGADO_TOKEN_FILE 覆盖。
set(_legado_token_file "$ENV{LEGADO_TOKEN_FILE}")
if(NOT _legado_token_file)
    set(_legado_token_file "${CMAKE_CURRENT_SOURCE_DIR}/../../legado-js-web/.my-token")
endif()
if(EXISTS "${_legado_token_file}")
    file(STRINGS "${_legado_token_file}" _legado_lines)
    foreach(_line IN LISTS _legado_lines)
        if(_line MATCHES "^BASE=(.+)$")
            string(STRIP "${CMAKE_MATCH_1}" _val)
            string(REGEX REPLACE "^['\"]|['\"]$" "" _val "${_val}")
            target_compile_definitions(${COMPONENT_LIB} PRIVATE "LEGADO_DEFAULT_BASE=\"${_val}\"")
        elseif(_line MATCHES "^TOKEN=(.+)$")
            string(STRIP "${CMAKE_MATCH_1}" _val)
            string(REGEX REPLACE "^['\"]|['\"]$" "" _val "${_val}")
            target_compile_definitions(${COMPONENT_LIB} PRIVATE "LEGADO_DEFAULT_TOKEN=\"${_val}\"")
        endif()
    endforeach()
endif()
