#include "esp_host.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "esp_log.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "../third_party/stb_truetype.h"

namespace th08 {
namespace {
constexpr const char* TAG = "th08_font";
std::vector<u8> g_font_bytes;
stbtt_fontinfo g_font{};
bool g_tried = false;
bool g_ready = false;

bool load_font() {
    if (g_tried) {
        return g_ready;
    }
    g_tried = true;
    const char* candidates[] = {
        "/fonts/japanese.ttf",
        "/fonts/msgothic.ttc",
        "/fonts/msgothic.ttf",
        "/fonts/ume-tgo4.ttf",
        "/fonts/NotoSansCJKjp-Regular.otf",
    };
    for (const char* path : candidates) {
        if (!sdl_read_file(path, g_font_bytes) || g_font_bytes.size() < 1024) {
            continue;
        }
        const int offset = stbtt_GetFontOffsetForIndex(g_font_bytes.data(), 0);
        if (offset < 0 || !stbtt_InitFont(&g_font, g_font_bytes.data(), offset)) {
            continue;
        }
        g_ready = true;
        ESP_LOGI(TAG, "字体: %s (%u bytes)", path,
                 unsigned(g_font_bytes.size()));
        return true;
    }
    ESP_LOGW(TAG, "未找到日文字体；把 msgothic.ttc/japanese.ttf 放到 "
                   "/sdcard/th08/fonts/");
    return false;
}
}  // namespace

bool sdl_glyph(i32 height, i32 weight, u16 code, JapaneseFont::Glyph& glyph,
               std::vector<u8>& pixels) {
    if (!load_font() || height <= 0) {
        return false;
    }
    (void)weight;
    const int index = stbtt_FindGlyphIndex(&g_font, code);
    if (index == 0) {
        return false;
    }
    const float scale = stbtt_ScaleForPixelHeight(&g_font, float(height));
    int advance = 0;
    int bearing = 0;
    stbtt_GetCodepointHMetrics(&g_font, code, &advance, &bearing);
    int x0 = 0;
    int y0 = 0;
    int x1 = 0;
    int y1 = 0;
    stbtt_GetCodepointBitmapBox(&g_font, code, scale, scale, &x0, &y0, &x1,
                                &y1);
    const int width = x1 - x0;
    const int lines = y1 - y0;
    if (width <= 0 || lines <= 0 || width > 256 || lines > 256) {
        return false;
    }
    std::vector<u8> coverage(std::size_t(width) * std::size_t(lines));
    stbtt_MakeCodepointBitmap(&g_font, coverage.data(), width, lines, width,
                              scale, scale, code);
    pixels.resize(coverage.size());
    for (std::size_t i = 0; i < coverage.size(); ++i) {
        pixels[i] = u8((unsigned(coverage[i]) * 15u + 127u) / 255u);
    }
    glyph.code = code;
    glyph.offset = 0;
    glyph.advance = i16(std::lround(float(advance) * scale));
    glyph.left = i16(x0);
    glyph.top = i16(y0);
    glyph.width = u16(width);
    glyph.height = u16(lines);
    return true;
}

void sdl_fonts_shutdown() {
    g_font_bytes.clear();
    g_font_bytes.shrink_to_fit();
    g_ready = false;
    g_tried = false;
}

}  // namespace th08
