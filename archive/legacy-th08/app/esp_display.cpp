#include "esp_graphics.hpp"

#include <algorithm>
#include <cstring>
#if CONFIG_TH08_AUTOSTART
#include <cstdio>
#endif

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "driver/ppa.h"

#include "TexturePixels.hpp"
#include "core/hardware/display.h"

namespace th08 {
namespace {
constexpr const char* TAG = "th08_disp";
constexpr int kOutW = 460;
constexpr int kOutH = 460;
constexpr int kGameW = 460;
constexpr int kGameH = 345;
constexpr int kGameY = 57;

u16* g_frames[2] = {};
u32 g_front = 0;
bool g_pending = false;
bool g_active = false;
ppa_client_handle_t g_ppa_display = nullptr;

inline u16 rgb565(const u8 b, const u8 g, const u8 r) {
    const u16 value = u16(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
    return u16((value >> 8) | (value << 8));  // QSPI panel expects big endian
}
}  // namespace

void esp_display_begin() {
    if (g_active) {
        return;
    }
    for (auto*& frame : g_frames) {
        frame = static_cast<u16*>(heap_caps_aligned_alloc(
            64, std::size_t(kOutW) * kOutH * sizeof(u16),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (frame == nullptr) {
            for (auto*& allocated : g_frames) {
                heap_caps_free(allocated);
                allocated = nullptr;
            }
            ESP_LOGE(TAG, "帧缓冲分配失败");
            return;
        }
        std::memset(frame, 0, std::size_t(kOutW) * kOutH * sizeof(u16));
    }
    display_draw_frame_raw(g_frames[0], 0, 0, kOutW, kOutH);
    ppa_client_config_t config = {};
    config.oper_type = PPA_OPERATION_SRM;
    config.max_pending_trans_num = 1;
    config.data_burst_length = PPA_DATA_BURST_LENGTH_128;
    if (ppa_register_client(&config, &g_ppa_display) != ESP_OK) {
        g_ppa_display = nullptr;
        ESP_LOGW(TAG, "PPA display init failed; using CPU conversion");
    }
    g_front = 0;
    g_pending = false;
    g_active = true;
    ESP_LOGI(TAG, "显示接管 %dx%d，游戏区 %dx%d@%d", kOutW, kOutH, kGameW,
             kGameH, kGameY);
}

void esp_display_end() {
    if (g_pending) {
        display_wait_frame_raw();
        g_pending = false;
    }
    for (auto*& frame : g_frames) {
        heap_caps_free(frame);
        frame = nullptr;
    }
    g_active = false;
}

bool esp_display_present(const TexturePixels& image) {
    if (!g_active || g_frames[0] == nullptr || g_frames[1] == nullptr ||
        !((image.width == 640 && image.height == 480) ||
          (image.width == 320 && image.height == 240) ||
          (image.width == 240 && image.height == 180) ||
          (image.width == 192 && image.height == 144) ||
          (image.width == 160 && image.height == 120)) ||
        image.format != 22) {
        return false;
    }
    if (g_pending) {
        display_wait_frame_raw();
        g_pending = false;
    }
    const u32 next = g_front ^ 1;
    u16* frame = g_frames[next];
    const u8* src = image.pixels.data();
    int x_map[kGameW];
    for (int x = 0; x < kGameW; ++x) {
        x_map[x] = (x * int(image.width)) / kGameW;
    }
    // Render the 4:3 image into the centred 460x345 window; the remaining
    // rows stay black from begin(). Sampling is nearest in either resolution.
    for (int y = 0; y < kGameH; ++y) {
        const int sy = (y * int(image.height)) / kGameH;
        const u8* row = src + std::size_t(sy) * image.width * 4;
        u16* out = frame + std::size_t(kGameY + y) * kOutW;
        for (int x = 0; x < kGameW; ++x) {
            const u8* p = row + std::size_t(x_map[x]) * 4;
            out[x] = rgb565(p[0], p[1], p[2]);
        }
    }
    const esp_err_t err =
        display_draw_frame_raw_async(frame + std::size_t(kGameY) * kOutW, 0,
                                     kGameY, kGameW, kGameH);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "draw_frame_raw_async: %s", esp_err_to_name(err));
        return false;
    }
    g_front = next;
    g_pending = true;
#if CONFIG_TH08_AUTOSTART
    static u32 frame_count = 0;
    ++frame_count;
    if (frame_count <= 4 || frame_count % 60 == 0) {
        u32 nonblack = 0;
        u32 hash = 2166136261u;
        for (int y = 0; y < kGameH; ++y) {
            for (int x = 0; x < kGameW; ++x) {
                const u16 pixel = g_frames[g_front][std::size_t(kGameY + y) * kOutW + x];
                nonblack += pixel != 0;
                hash = (hash ^ pixel) * 16777619u;
            }
        }
        std::printf("TH08_FRAME frame=%u nonblack=%u hash=%08x\n",
                    unsigned(frame_count), unsigned(nonblack), unsigned(hash));
    }
    if (frame_count == 4) {
        std::printf("TH08_THUMBNAIL 92 69 rgb565be\n");
        for (int y = 0; y < 69; ++y) {
            std::printf("TH08_ROW %02d ", y);
            for (int x = 0; x < 92; ++x) {
                const u16 pixel = g_frames[g_front][std::size_t(kGameY + y * 5 + 2) * kOutW + x * 5 + 2];
                std::printf("%04x", unsigned(pixel));
            }
            std::printf("\n");
        }
    }
#endif
    return true;
}

}  // namespace th08

extern "C" void th08_display_begin(void) { th08::esp_display_begin(); }
extern "C" void th08_display_end(void) { th08::esp_display_end(); }
