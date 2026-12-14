#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "../upstream/web/cpp/game/JapaneseFonts.hpp"

extern "C" bool th08_jpeg_decode_rgb565_into(const uint8_t* data, uint32_t len,
                                             uint32_t* width, uint32_t* height,
                                             std::vector<uint8_t>* out);

bool esp_alloc_arena_reserve(size_t bytes);
void esp_alloc_arena_enable(bool enabled);
void esp_alloc_arena_release(void);
bool esp_th08_texture_arena_prepare(void);

namespace th08 {
class BrowserRuntime;
class ArchiveSource;
class FileDevice;

bool sdl_read_file(const char* path, std::vector<u8>& result);
bool sdl_decode_image(BrowserRuntime& runtime, const char* name,
                      const std::vector<u8>& bytes);
bool sdl_decode_rgba(const u8* bytes, u32 size, u32& width, u32& height,
                     std::vector<u8>& rgba);
bool sdl_glyph(i32 height, i32 weight, u16 code, JapaneseFont::Glyph& glyph,
               std::vector<u8>& pixels);
u32 sdl_game_time();
void sdl_fonts_shutdown();

// ESP32-specific host hooks used by the session and the embedded platform.
std::string esp_th08_data_path(const char* name);
std::string esp_th08_save_path(const char* name);
bool esp_th08_prepare_storage();
void esp_th08_load_saves(BrowserRuntime& runtime);
FileDevice& esp_file_device();
std::unique_ptr<ArchiveSource> esp_open_archive();
bool esp_th08_light_resource(const char* name, const u8** data, u32* size);
}  // namespace th08
