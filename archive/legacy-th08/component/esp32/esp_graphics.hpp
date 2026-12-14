#pragma once

#include <cstdint>

namespace th08 {
class TextureStore;
struct TexturePixels;

void esp_graphics_bind_store(TextureStore* store);
void esp_graphics_set_backbuffer(uint32_t handle);
void esp_graphics_begin_frame();
void esp_graphics_end_frame();
bool esp_graphics_ready();

// Implemented in esp_display.cpp. Receives the game's 640x480 BGRX backbuffer
// and presents it to the QSPI panel.
bool esp_display_present(const TexturePixels& image);
void esp_display_begin();
void esp_display_end();
}  // namespace th08
