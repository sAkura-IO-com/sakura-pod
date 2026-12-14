set(TH08_GAME_DIR "${CMAKE_CURRENT_SOURCE_DIR}/upstream/web/cpp/game")
file(GLOB TH08_GAME_SOURCES "${TH08_GAME_DIR}/*.cpp")
list(REMOVE_ITEM TH08_GAME_SOURCES
    "${TH08_GAME_DIR}/LocalizationStub.cpp")

idf_component_register(
    SRCS
        ${TH08_GAME_SOURCES}
        "upstream/web/cpp/platform/BrowserRuntime.cpp"
        "upstream/web/cpp/platform/GameAudioManager.cpp"
        "upstream/web/cpp/platform/ResourceManager.cpp"
        "upstream/web/cpp/third_party/softfloat.c"
        "esp32/esp_alloc.cpp"
        "esp32/esp_audio.cpp"
        "esp32/esp_files.cpp"
        "esp32/esp_font.cpp"
        "esp32/esp_graphics.cpp"
        "esp32/esp_jpeg.cpp"
        "esp32/esp_png.cpp"
        "third_party/puff/puff.c"
        "esp32/esp_stb_image.cpp"
    INCLUDE_DIRS
        "include"
        "esp32"
        "upstream/web/cpp/game"
        "upstream/web/cpp/platform"
        "upstream/portable/sdl"
        "upstream/portable/numeric"
        "upstream/portable/input"
        "upstream/common/include"
        "third_party"
    EMBED_FILES
        "assets/cp932.bin"
        "assets/blend.bin"
    REQUIRES
        esp_timer
        esp_psram
        fatfs
        vfs
        sdmmc
        esp_driver_gpio
        espressif__esp_jpeg
        esp_driver_ppa
)

# Optional locally generated lightweight ANM pack. It is built from the user's
# own archive by tools/th08_light_assets.py and is never required for a clean build.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/th08_light_pack.bin")
    target_add_binary_data(${COMPONENT_LIB} "assets/th08_light_pack.bin" "BINARY")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TH08_HAS_LIGHT_PACK=1)
endif()

target_compile_options(${COMPONENT_LIB} PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-std=c++17>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
    -fno-strict-aliasing
    -ffp-contract=off
    -Wno-error
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-unused-parameter>
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-sign-compare>
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-missing-field-initializers>
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-narrowing>
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-write-strings>
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-format>
)
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    TH_ESP32=1
    TH_NATIVE_PLATFORM=1
    TH_ENABLE_THCRAP=1
)

set_source_files_properties(
    "upstream/web/cpp/third_party/softfloat.c"
    PROPERTIES COMPILE_OPTIONS "-DSOFTFLOAT_FAST_INT64;-DINLINE_LEVEL=5;-O2;-w"
)

# The game's hot rasterizer is deliberately separate from the large generated
# tables and menu code so the linker can keep its inner loops tight.
set_source_files_properties(
    "esp32/esp_graphics.cpp"
    PROPERTIES COMPILE_OPTIONS "-O2"
)
