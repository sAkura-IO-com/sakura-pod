#include "esp_graphics.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "driver/ppa.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#if CONFIG_TH08_AUTOSTART
#include "esp_timer.h"
#endif

#include "../upstream/web/cpp/game/AnmLayout.hpp"
#include "../upstream/web/cpp/game/TexturePixels.hpp"
#include "../upstream/web/cpp/game/TextureStore.hpp"
#include "../upstream/web/cpp/platform/PlatformDevices.hpp"
#include "../upstream/portable/sdl/GraphicsState.hpp"

namespace th08 {
namespace {
constexpr const char* TAG = "th08_gfx";
constexpr float kWorldScale = 0.25f;  // 160x120 world, integer 4x PPA upscale
constexpr bool kUsePpaBlend = true;
ppa_client_handle_t g_ppa_blend = nullptr;
ppa_client_handle_t g_ppa_srm = nullptr;
u8* g_ppa_scratch = nullptr;
constexpr u32 kPpaScratchPixels = 256 * 256;
volatile u32 g_ppa_submitted = 0;
volatile u32 g_ppa_completed = 0;

bool ppa_done_callback(ppa_client_handle_t, ppa_event_data_t*, void*) {
    ++g_ppa_completed;
    return false;
}

void wait_ppa() {
    const int64_t deadline = esp_timer_get_time() + 200000;
    while (g_ppa_submitted != g_ppa_completed && esp_timer_get_time() < deadline) {
        vTaskDelay(1);
    }
}
#if CONFIG_TH08_AUTOSTART
u64 g_copy_us = 0, g_draw_us = 0, g_clear_us = 0;
u32 g_candidate_pixels = 0, g_draw_calls = 0, g_fast_calls = 0, g_hw_calls = 0;
u32 g_hw_attempts = 0, g_hw_failmask = 0, g_hw_error = 0;
u64 g_replay_us = 0;
u64 g_ui_job_us[64] = {};
u32 g_ui_job_frames = 0;
struct PhaseTimer {
    u64& total;
    int64_t started = esp_timer_get_time();
    explicit PhaseTimer(u64& value) : total(value) {}
    ~PhaseTimer() { total += u64(esp_timer_get_time() - started); }
};
#endif

struct RGBA {
    float r = 0, g = 0, b = 0, a = 1;
};

inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
inline u32 div255(u32 value) { return (value * 257 + 32768) >> 16; }
inline float saturate(float v) { return clamp01(v); }
inline float mixf(float a, float b, float t) { return a + (b - a) * t; }

RGBA from_d3d(u32 c) {
    return {float((c >> 16) & 255) / 255.0f, float((c >> 8) & 255) / 255.0f,
            float(c & 255) / 255.0f, float((c >> 24) & 255) / 255.0f};
}

u32 to_d3d(const RGBA& c) {
    const u32 r = u32(clamp01(c.r) * 255.0f + 0.5f);
    const u32 g = u32(clamp01(c.g) * 255.0f + 0.5f);
    const u32 b = u32(clamp01(c.b) * 255.0f + 0.5f);
    const u32 a = u32(clamp01(c.a) * 255.0f + 0.5f);
    return (a << 24) | (r << 16) | (g << 8) | b;
}

RGBA read_pixel(const TexturePixels& image, u32 x, u32 y) {
    if (x >= image.width || y >= image.height) {
        return {};
    }
    const u32 fmt = image.format;
    const u8* base = image.pixels.data() + std::size_t(y) * image.width *
                                              TexturePixels::describe(fmt).bytes;
    switch (fmt) {
        case 20: {  // Bgr8
            const u8* p = base + x * 3;
            return {p[2] / 255.0f, p[1] / 255.0f, p[0] / 255.0f, 1};
        }
        case 21: {  // Bgra8
            const u8* p = base + x * 4;
            return {p[2] / 255.0f, p[1] / 255.0f, p[0] / 255.0f,
                    p[3] / 255.0f};
        }
        case 22: {  // Bgrx8
            const u8* p = base + x * 4;
            return {p[2] / 255.0f, p[1] / 255.0f, p[0] / 255.0f, 1};
        }
        case 23: {  // Rgb565
            u16 n = 0;
            std::memcpy(&n, base + x * 2, 2);
            return {float((n >> 11) & 31) / 31.0f, float((n >> 5) & 63) / 63.0f,
                    float(n & 31) / 31.0f, 1};
        }
        case 24: {  // Xrgb1555
            u16 n = 0;
            std::memcpy(&n, base + x * 2, 2);
            return {float((n >> 10) & 31) / 31.0f, float((n >> 5) & 31) / 31.0f,
                    float(n & 31) / 31.0f, 1};
        }
        case 25: {  // Argb1555
            u16 n = 0;
            std::memcpy(&n, base + x * 2, 2);
            return {float((n >> 10) & 31) / 31.0f, float((n >> 5) & 31) / 31.0f,
                    float(n & 31) / 31.0f, (n & 0x8000) ? 1.0f : 0.0f};
        }
        case 26: {  // Argb4444
            u16 n = 0;
            std::memcpy(&n, base + x * 2, 2);
            return {float((n >> 8) & 15) / 15.0f, float((n >> 4) & 15) / 15.0f,
                    float(n & 15) / 15.0f, float((n >> 12) & 15) / 15.0f};
        }
        case 28: {  // Alpha8
            return {1, 1, 1, base[x] / 255.0f};
        }
        case 50: {  // Luminance8
            const float v = base[x] / 255.0f;
            return {v, v, v, 1};
        }
        case 51: {  // LuminanceAlpha8
            const u8* p = base + x * 2;
            const float v = p[0] / 255.0f;
            return {v, v, v, p[1] / 255.0f};
        }
        default:
            return {};
    }
}

void write_pixel(TexturePixels& image, u32 x, u32 y, const RGBA& c) {
    if (x >= image.width || y >= image.height) {
        return;
    }
    u8* base = image.pixels.data() + std::size_t(y) * image.width *
                                      TexturePixels::describe(image.format).bytes;
    const u8 r = u8(clamp01(c.r) * 255.0f + 0.5f);
    const u8 g = u8(clamp01(c.g) * 255.0f + 0.5f);
    const u8 b = u8(clamp01(c.b) * 255.0f + 0.5f);
    const u8 a = u8(clamp01(c.a) * 255.0f + 0.5f);
    switch (image.format) {
        case 20: {
            u8* p = base + x * 3;
            p[0] = b;
            p[1] = g;
            p[2] = r;
            break;
        }
        case 21:
        case 22: {
            u8* p = base + x * 4;
            p[0] = b;
            p[1] = g;
            p[2] = r;
            p[3] = image.format == 21 ? a : 255;
            break;
        }
        case 23: {
            const u16 n = u16((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
            std::memcpy(base + x * 2, &n, 2);
            break;
        }
        case 24: {
            const u16 n = u16((r >> 3) << 10 | (g >> 3) << 5 | (b >> 3));
            std::memcpy(base + x * 2, &n, 2);
            break;
        }
        case 25: {
            const u16 n = u16((a >= 128 ? 0x8000 : 0) | (r >> 3) << 10 |
                              (g >> 3) << 5 | (b >> 3));
            std::memcpy(base + x * 2, &n, 2);
            break;
        }
        case 26: {
            const u16 n = u16((a >> 4) << 12 | (r >> 4) << 8 | (g >> 4) << 4 |
                              (b >> 4));
            std::memcpy(base + x * 2, &n, 2);
            break;
        }
        case 28:
            base[x] = a;
            break;
        case 50:
            base[x] = r;
            break;
        default:
            break;
    }
}

inline float edge(float ax, float ay, float bx, float by, float px, float py) {
    return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
}

struct Vertex {
    float x = 0, y = 0, z = 0, w = 1;
    float u = 0, v = 0;
    float fog = 1;
    RGBA color{1, 1, 1, 1};
    RGBA specular{1, 1, 1, 1};
};

struct Clip4 {
    float x = 0, y = 0, z = 0, w = 1;
};

class EspGraphics final : public ZunGraphics {
public:
    EspGraphics() {
        for (auto& matrix : matrix_) {
            matrix.identity();
        }
    }
    PipelineState& pipeline() override { return state_; }
    void prepare_texture(u32) override {}
    bool resample(u32, const TextureRect&, u32, const TextureRect&, bool) override {
        return false;
    }
    void flush() override {}
    void composite_world() {
        if (main_target_ == nullptr || world_.image.pixels.empty()) return;
        wait_ppa();
        const u32 scale_x = main_target_->image.width / world_.image.width;
        const u32 scale_y = main_target_->image.height / world_.image.height;
        if (scale_x > 0 && scale_y > 0 &&
            scale_x * world_.image.width == main_target_->image.width &&
            scale_y * world_.image.height == main_target_->image.height) {
            for (u32 sy = 0; sy < world_.image.height; ++sy) {
                const u32* source = reinterpret_cast<const u32*>(
                    world_.image.pixels.data() + std::size_t(sy) * world_.image.width * 4);
                u32* first = reinterpret_cast<u32*>(
                    main_target_->image.pixels.data() +
                    std::size_t(sy * scale_y) * main_target_->image.width * 4);
                for (u32 sx = 0; sx < world_.image.width; ++sx) {
                    u32* pixel = first + std::size_t(sx) * scale_x;
                    for (u32 i = 0; i < scale_x; ++i) pixel[i] = source[sx];
                }
                for (u32 row = 1; row < scale_y; ++row) {
                    std::memcpy(first + std::size_t(row) * main_target_->image.width,
                                first, std::size_t(main_target_->image.width) * 4);
                }
            }
            main_target_->revision++;
            return;
        }
        for (u32 y = 0; y < main_target_->image.height; ++y) {
            const u32 sy = y * world_.image.height / main_target_->image.height;
            const u8* source = world_.image.pixels.data() +
                               std::size_t(sy) * world_.image.width * 4;
            u32* output = reinterpret_cast<u32*>(main_target_->image.pixels.data() +
                                                 std::size_t(y) * main_target_->image.width * 4);
            for (u32 x = 0; x < main_target_->image.width; ++x) {
                const u32 sx = x * world_.image.width / main_target_->image.width;
                u32 pixel = 0;
                std::memcpy(&pixel, source + std::size_t(sx) * 4, 4);
                output[x] = pixel;
            }
        }
        main_target_->revision++;
    }
    void texture(u32 handle) override {
        texture_ = handle;
        auto* record = store_ != nullptr ? store_->get(handle) : nullptr;
        native_call_ = record != nullptr && record->native_ui;
        if (native_call_ && !ui_started_) {
            composite_world();
            ui_started_ = true;
        }
        if (native_call_ || ui_started_) {
            target_ = main_target_;
            render_scale_ = 1.0f;
        } else {
            target_ = &world_;
            render_scale_ = kWorldScale;
        }
    }
    void transform(MatrixParameter kind, const Matrix4& matrix) override {
        matrix_[u32(kind)] = matrix;
    }
    void viewport(const Viewport& viewport) override {
        viewport_ = viewport;
        viewport_.x = int(float(viewport.x) * render_scale_);
        viewport_.y = int(float(viewport.y) * render_scale_);
        viewport_.width = int(float(viewport.width) * render_scale_);
        viewport_.height = int(float(viewport.height) * render_scale_);
    }

    void draw(Primitive primitive, VertexFormat format, const void* vertices,
              u32 count) override {
        if (!ready() || vertices == nullptr || count == 0) {
            return;
        }
        wait_ppa();
#if CONFIG_TH08_AUTOSTART
        PhaseTimer debug_phase(g_draw_us);
        ++g_draw_calls;
#endif
        const VertexLayout layout =
            format == VertexFormat::World
                ? VertexLayout::WorldUv
                : format == VertexFormat::ColoredWorld
                      ? VertexLayout::WorldColorUv
                      : format == VertexFormat::Screen
                            ? VertexLayout::ScreenColorUv
                            : VertexLayout::ScreenColor;
        const VertexAttributes attrs = attributes(layout);
        const u32 stride = touhou::graphics::stride(layout);
        const auto* bytes = static_cast<const u8*>(vertices);
        texture_image_ = replay_image_;
        if (texture_image_ == nullptr && texture_ != 0 && store_ != nullptr) {
            if (auto* record = store_->get(texture_)) {
                texture_image_ = &record->image;
            }
        }
        factor_ = from_d3d(state_.textureFactor);
        auto get = [&](u32 i) { return read_vertex(bytes + std::size_t(i) * stride, attrs, layout); };

        if (layout == VertexLayout::ScreenColor && primitive == Topology::Strip && count == 4 &&
            fast_screen_rect(get(0), get(1), get(2), get(3))) {
            return;
        }
        if (layout == VertexLayout::ScreenColorUv) {
            if (primitive == Topology::Strip && count == 4 &&
                fast_screen_quad(get(0), get(1), get(2), get(3))) {
                return;
            }
            if (primitive == Topology::Triangles && count % 6 == 0) {
                u32 first = 0;
                while (first + 5 < count &&
                       fast_screen_quad(get(first), get(first + 1), get(first + 2),
                                        get(first + 5))) {
                    first += 6;
                }
                for (u32 i = first; i + 2 < count; i += 3) {
                    triangle(get(i), get(i + 1), get(i + 2));
                }
                return;
            }
        }

        if (primitive == Topology::Triangles) {
            for (u32 i = 0; i + 2 < count; i += 3) {
                triangle(get(i), get(i + 1), get(i + 2));
            }
        } else if (primitive == Topology::Strip) {
            for (u32 i = 0; i + 2 < count; ++i) {
                if (i & 1) {
                    triangle(get(i + 1), get(i), get(i + 2));
                } else {
                    triangle(get(i), get(i + 1), get(i + 2));
                }
            }
        } else if (primitive == Topology::Fan) {
            for (u32 i = 1; i + 1 < count; ++i) {
                triangle(get(0), get(i), get(i + 1));
            }
        } else if (primitive == Topology::Lines) {
            for (u32 i = 0; i + 1 < count; i += 2) {
                line(get(i), get(i + 1));
            }
        } else if (primitive == Topology::LineStrip) {
            for (u32 i = 0; i + 1 < count; ++i) {
                line(get(i), get(i + 1));
            }
        } else if (primitive == Topology::Points) {
            for (u32 i = 0; i < count; ++i) {
                point(get(i));
            }
        }
    }

    void clear(u32 flags, u32 color, float depth, u32) override {
        if (!ready()) {
            return;
        }
        wait_ppa();
#if CONFIG_TH08_AUTOSTART
        PhaseTimer debug_phase(g_clear_us);
#endif
        const int x0 = std::max(0, int(viewport_.x));
        const int y0 = std::max(0, int(viewport_.y));
        const int x1 = std::min(int(target_->image.width), int(viewport_.x + viewport_.width));
        const int y1 = std::min(int(target_->image.height), int(viewport_.y + viewport_.height));
        if (x1 <= x0 || y1 <= y0) {
            return;
        }
        if (flags & 1) {
            const RGBA c = from_d3d(color);
            if (target_->image.format == 22) {
                const u32 packed = (u32(clamp01(c.a) * 255.0f + 0.5f) << 24) |
                                   (u32(clamp01(c.r) * 255.0f + 0.5f) << 16) |
                                   (u32(clamp01(c.g) * 255.0f + 0.5f) << 8) |
                                   u32(clamp01(c.b) * 255.0f + 0.5f);
                for (int y = y0; y < y1; ++y) {
                    auto* row = reinterpret_cast<u32*>(target_->image.pixels.data() +
                        (std::size_t(y) * target_->image.width + u32(x0)) * 4);
                    std::fill_n(row, x1 - x0, packed);
                }
            } else {
                for (int y = y0; y < y1; ++y) {
                    for (int x = x0; x < x1; ++x) {
                        write_pixel(target_->image, u32(x), u32(y), c);
                    }
                }
            }
        }
        if ((flags & 2) && !depth_.empty()) {
            const u16 d = u16(clamp01(depth) * 65535.0f + 0.5f);
            for (int y = y0; y < y1; ++y) {
                std::fill(depth_.begin() + std::size_t(y) * depth_width_ + x0,
                          depth_.begin() + std::size_t(y) * depth_width_ + x1, d);
            }
        }
    }

    bool present(u32) override {
        if (!ready()) {
            return false;
        }
        if (!ui_started_) {
            composite_world();
        }
        target_ = main_target_;
        render_scale_ = 1.0f;
        const int64_t replay_started = esp_timer_get_time();
        replaying_ = true;
        u32 command_index = 0;
        for (auto& command : ui_commands_) {
            const int64_t command_start = esp_timer_get_time();
            state_ = command.state;
            viewport_ = command.viewport;
            replay_image_ = command.image;
            texture(command.texture);
            draw(command.primitive, command.format, command.bytes.data(), command.count);
            replay_image_ = nullptr;
            if (command_index < 64) {
                g_ui_job_us[command_index] += u64(esp_timer_get_time() - command_start);
            }
            ++command_index;
        }
        replaying_ = false;
        ui_commands_.clear();
        wait_ppa();
#if CONFIG_TH08_AUTOSTART
        g_replay_us = u64(esp_timer_get_time() - replay_started);
        if (++g_ui_job_frames % 60 == 0) {
            for (u32 i = 0; i < 64; ++i) {
                if (g_ui_job_us[i] != 0) {
                    std::printf("TH08_UIJOB index=%u us=%llu\n", unsigned(i),
                                static_cast<unsigned long long>(g_ui_job_us[i]));
                    g_ui_job_us[i] = 0;
                }
            }
        }
#endif
#if CONFIG_TH08_AUTOSTART
        const int64_t started = esp_timer_get_time();
        const bool shown = esp_display_present(target_->image);
        static u32 frame_index = 0;
        ++frame_index;
        if (frame_index <= 4 || frame_index % 60 == 0) {
            ESP_LOGI(TAG,
                     "phases copy=%llu draw=%llu replay=%llu clear=%llu present=%llu ms pixels=%u calls=%u fast=%u hw=%u/%u fail=%x err=%x",
                     static_cast<unsigned long long>(g_copy_us / 1000),
                     static_cast<unsigned long long>(g_draw_us / 1000),
                     static_cast<unsigned long long>(g_replay_us / 1000),
                     static_cast<unsigned long long>(g_clear_us / 1000),
                     static_cast<unsigned long long>((esp_timer_get_time() - started) / 1000),
                     unsigned(g_candidate_pixels), unsigned(g_draw_calls),
                     unsigned(g_fast_calls), unsigned(g_hw_calls),
                     unsigned(g_hw_attempts), unsigned(g_hw_failmask), unsigned(g_hw_error));
        }
        g_copy_us = g_draw_us = g_clear_us = 0;
        g_replay_us = 0;
        g_candidate_pixels = g_draw_calls = g_fast_calls = g_hw_calls = 0;
        g_hw_attempts = g_hw_failmask = g_hw_error = 0;
        target_ = &world_;
        render_scale_ = kWorldScale;
        native_call_ = false;
        ui_started_ = false;
        return shown;
#else
        return esp_display_present(target_->image);
#endif
    }

    void read(u32) override {}
    void discard() override {}
    void copy(u32 source, const TextureRect& rect, u32 destination, i32 x,
              i32 y) override {
        wait_ppa();
#if CONFIG_TH08_AUTOSTART
        PhaseTimer debug_phase(g_copy_us);
#endif
        auto* src = store_ != nullptr ? store_->get(source) : nullptr;
        auto* dst = store_ != nullptr ? store_->get(destination) : nullptr;
        if (destination == back_ && !ui_started_) {
            dst = &world_;
        }
        if (destination == back_ && ui_started_) {
            dst = main_target_;
        }
        if (src == nullptr || dst == nullptr) {
            return;
        }
        const int width = std::min(rect.right - rect.left, int(dst->image.width) - x);
        const int height = std::min(rect.bottom - rect.top, int(dst->image.height) - y);
        const auto src_format = src->image.format;
        const auto dst_format = dst->image.format;
        const auto src_bytes = TexturePixels::describe(src_format).bytes;
        const auto dst_bytes = TexturePixels::describe(dst_format).bytes;
        const int source_width = rect.right - rect.left;
        const int source_height = rect.bottom - rect.top;
        if (rect.left == 0 && rect.top == 0 && x == 0 && y == 0 &&
            source_width >= int(dst->image.width) &&
            source_height >= int(dst->image.height) &&
            (source_width != int(dst->image.width) ||
             source_height != int(dst->image.height))) {
            for (u32 row = 0; row < dst->image.height; ++row) {
                const u32 sy = u32(std::size_t(row) * source_height / dst->image.height);
                const u8* source = src->image.pixels.data() +
                    std::size_t(sy) * src->image.width * src_bytes;
                u8* destination = dst->image.pixels.data() +
                    std::size_t(row) * dst->image.width * dst_bytes;
                for (u32 col = 0; col < dst->image.width; ++col) {
                    const u32 sx = u32(std::size_t(col) * source_width / dst->image.width);
                    if (src_format == dst_format) {
                        std::memcpy(destination, source + std::size_t(sx) * src_bytes, src_bytes);
                    } else {
                        TexturePixels::convert(destination, dst_format,
                                               source + std::size_t(sx) * src_bytes, src_format, 1);
                    }
                    destination += dst_bytes;
                }
            }
            dst->revision++;
            return;
        }
        if (width > 0 && height > 0 && rect.left >= 0 && rect.top >= 0 && x >= 0 && y >= 0 &&
            rect.right <= int(src->image.width) && rect.bottom <= int(src->image.height) &&
            x + width <= int(dst->image.width) && y + height <= int(dst->image.height)) {
            for (int row = 0; row < height; ++row) {
                const u8* source = src->image.pixels.data() +
                    (std::size_t(rect.top + row) * src->image.width + u32(rect.left)) * src_bytes;
                u8* destination = dst->image.pixels.data() +
                    (std::size_t(y + row) * dst->image.width + u32(x)) * dst_bytes;
                if (src_format == dst_format) {
                    std::memmove(destination, source, std::size_t(width) * src_bytes);
                } else if (src_format == 23 && dst_format == 22) {
                    for (int col = 0; col < width; ++col) {
                        u16 pixel = 0;
                        std::memcpy(&pixel, source + std::size_t(col) * 2, 2);
                        const u32 red = (pixel >> 11) & 31;
                        const u32 green = (pixel >> 5) & 63;
                        const u32 blue = pixel & 31;
                        destination[col * 4] = u8((blue * 255 + 15) / 31);
                        destination[col * 4 + 1] = u8((green * 255 + 31) / 63);
                        destination[col * 4 + 2] = u8((red * 255 + 15) / 31);
                        destination[col * 4 + 3] = 0;
                    }
                } else {
                    TexturePixels::convert(destination, dst_format, source, src_format, width);
                }
            }
            dst->revision++;
            return;
        }
        for (int row = 0; row < height; ++row) {
            for (int col = 0; col < width; ++col) {
                const int sx = rect.left + col;
                const int sy = rect.top + row;
                if (sx < 0 || sy < 0 || u32(sx) >= src->image.width ||
                    u32(sy) >= src->image.height || x + col < 0 || y + row < 0) {
                    continue;
                }
                const u8* source = src->image.pixels.data() +
                                   (std::size_t(sy) * src->image.width + u32(sx)) * src_bytes;
                u8* destination = dst->image.pixels.data() +
                                  (std::size_t(y + row) * dst->image.width + u32(x + col)) * dst_bytes;
                TexturePixels::convert(destination, dst_format, source, src_format, 1);
            }
        }
        dst->revision++;
    }

    void bind_store(TextureStore* store) { store_ = store; }
    void set_backbuffer(u32 handle) {
        back_ = handle;
        main_target_ = store_ != nullptr ? store_->get(handle) : nullptr;
        target_ = &world_;
        if (main_target_ != nullptr) {
            world_.image.create(160, 120, 22);
            if (world_.image.pixels.empty()) {
                target_ = main_target_;
                render_scale_ = 1.0f;
            }
            depth_width_ = main_target_->image.width;
            depth_height_ = main_target_->image.height;
            // The ESP32 2D renderer never consumes a depth buffer. Avoid a
            // 614 KB allocation and leave that memory to native-resolution art.
            depth_.clear();
        }
    }
    bool ready() const { return target_ != nullptr && !target_->image.pixels.empty(); }

private:
    Vertex read_vertex(const u8* p, const VertexAttributes& attrs,
                       VertexLayout layout) const {
        Vertex v;
        if (attrs.screen) {
            std::memcpy(&v.x, p + 0, 4);
            std::memcpy(&v.y, p + 4, 4);
            std::memcpy(&v.z, p + 8, 4);
            std::memcpy(&v.w, p + 12, 4);
            if (!std::isfinite(v.w) || v.w == 0) {
                v.w = 1;
            }
        } else {
            std::memcpy(&v.x, p + 0, 4);
            std::memcpy(&v.y, p + 4, 4);
            std::memcpy(&v.z, p + 8, 4);
            v.w = 1;
        }
        if (attrs.diffuse != VertexAttributes::absent) {
            u32 color = 0;
            std::memcpy(&color, p + attrs.diffuse, 4);
            v.color = from_d3d(color);
        }
        if (attrs.specular != VertexAttributes::absent) {
            u32 color = 0;
            std::memcpy(&color, p + attrs.specular, 4);
            v.specular = from_d3d(color);
        }
        if (attrs.uv != VertexAttributes::absent) {
            std::memcpy(&v.u, p + attrs.uv, 4);
            std::memcpy(&v.v, p + attrs.uv + 4, 4);
        }

        if (attrs.screen) {
            v.x /= v.w;
            v.y /= v.w;
            v.z /= v.w;
            v.x *= render_scale_;
            v.y *= render_scale_;
        } else {
            Vec3 pos{v.x, v.y, v.z};
            Vec3 world = pos;
            world = transform_point(world, matrix_[u32(MatrixKind::World)]);
            Vec3 view = transform_point(world, matrix_[u32(MatrixKind::View)]);
            const float eye_z = view.z;
            const float eye_len = std::sqrt(view.x * view.x + view.y * view.y +
                                            view.z * view.z);
            const Clip4 clip = transform_point4(world, matrix_[u32(MatrixKind::View)],
                                                matrix_[u32(MatrixKind::Projection)]);
            if (clip.w <= 0.00001f) {
                v.w = -1;
                return v;
            }
            const float ndc_x = clip.x / clip.w;
            const float ndc_y = clip.y / clip.w;
            const float ndc_z = clip.z / clip.w;
            v.x = (ndc_x + 1.0f) * 0.5f * float(viewport_.width) +
                  float(viewport_.x);
            v.y = (1.0f - ndc_y) * 0.5f * float(viewport_.height) +
                  float(viewport_.y);
            v.z = ndc_z * (viewport_.max_z - viewport_.min_z) + viewport_.min_z;
            v.w = clip.w;
            if (state_.fog) {
                const float z = state_.rangeFog ? eye_len : std::fabs(eye_z);
                float f = 1;
                if (state_.fogMode == FogMode::Exponential) {
                    f = std::exp(-state_.fogDensity * z);
                } else if (state_.fogMode == FogMode::ExponentialSquared) {
                    const float q = state_.fogDensity * z;
                    f = std::exp(-q * q);
                } else if (state_.fogMode == FogMode::Linear) {
                    f = (state_.fogFar - z) / (state_.fogFar - state_.fogNear);
                }
                v.fog = clamp01(f);
            } else {
                v.fog = 1;
            }
            if (state_.textureTransform) {
                const float su = v.u;
                const float sv = v.v;
                const auto& m = matrix_[u32(MatrixKind::Texture)];
                v.u = su * m.m[0][0] + sv * m.m[1][0] + m.m[3][0];
                v.v = su * m.m[0][1] + sv * m.m[1][1] + m.m[3][1];
            }
        }
        if (attrs.screen) {
            v.fog = state_.fog ? clamp01(v.specular.a) : 1;
        }
        return v;
    }

    static Vec3 transform_point(const Vec3& in, const Matrix4& m) {
        const float x = in.x * m.m[0][0] + in.y * m.m[1][0] + in.z * m.m[2][0] +
                        m.m[3][0];
        const float y = in.x * m.m[0][1] + in.y * m.m[1][1] + in.z * m.m[2][1] +
                        m.m[3][1];
        const float z = in.x * m.m[0][2] + in.y * m.m[1][2] + in.z * m.m[2][2] +
                        m.m[3][2];
        const float w = in.x * m.m[0][3] + in.y * m.m[1][3] + in.z * m.m[2][3] +
                        m.m[3][3];
        if (std::fabs(w) > 0.00001f && std::fabs(w - 1.0f) > 0.00001f) {
            return {x / w, y / w, z / w};
        }
        return {x, y, z};
    }

    static Clip4 transform_point4(const Vec3& in, const Matrix4& view, const Matrix4& projection) {
        const float vx = in.x * view.m[0][0] + in.y * view.m[1][0] +
                         in.z * view.m[2][0] + view.m[3][0];
        const float vy = in.x * view.m[0][1] + in.y * view.m[1][1] +
                         in.z * view.m[2][1] + view.m[3][1];
        const float vz = in.x * view.m[0][2] + in.y * view.m[1][2] +
                         in.z * view.m[2][2] + view.m[3][2];
        const float vw = in.x * view.m[0][3] + in.y * view.m[1][3] +
                         in.z * view.m[2][3] + view.m[3][3];
        return {vx * projection.m[0][0] + vy * projection.m[1][0] +
                    vz * projection.m[2][0] + vw * projection.m[3][0],
                vx * projection.m[0][1] + vy * projection.m[1][1] +
                    vz * projection.m[2][1] + vw * projection.m[3][1],
                vx * projection.m[0][2] + vy * projection.m[1][2] +
                    vz * projection.m[2][2] + vw * projection.m[3][2],
                vx * projection.m[0][3] + vy * projection.m[1][3] +
                    vz * projection.m[2][3] + vw * projection.m[3][3]};
    }

    RGBA texture_texel(const TexturePixels& image, float u, float v,
                       Filter filter, Address address_u, Address address_v) const {
        const Address address = address_u;
        const Address address_v_used = address_v;
        auto wrap = [address](float value) {
            if (value >= 0.0f && value < 1.0f) {
                return value;
            }
            if (address == Address::Repeat) {
                return value - std::floor(value);
            }
            if (address == Address::Mirror) {
                const float f = std::floor(value);
                const float frac = value - f;
                return (int(f) & 1) ? 1.0f - frac : frac;
            }
            return clamp01(value);
        };
        auto wrap_v = [address_v_used](float value) {
            if (value >= 0.0f && value < 1.0f) {
                return value;
            }
            if (address_v_used == Address::Repeat) {
                return value - std::floor(value);
            }
            if (address_v_used == Address::Mirror) {
                const float f = std::floor(value);
                const float frac = value - f;
                return (int(f) & 1) ? 1.0f - frac : frac;
            }
            return clamp01(value);
        };
        u = wrap(u);
        v = wrap_v(v);
        if (filter == Filter::Nearest) {
            const int x = std::min(int(image.width) - 1,
                                   std::max(0, int(u * float(image.width))));
            const int y = std::min(int(image.height) - 1,
                                   std::max(0, int(v * float(image.height))));
            return read_pixel(image, u32(x), u32(y));
        }
        const float fx = u * float(image.width) - 0.5f;
        const float fy = v * float(image.height) - 0.5f;
        const int x0 = fx >= 0.0f ? int(fx) : int(std::floor(fx));
        const int y0 = fy >= 0.0f ? int(fy) : int(std::floor(fy));
        const float tx = fx - float(x0);
        const float ty = fy - float(y0);
        auto fetch = [&](int x, int y) {
            if (address_u == Address::Repeat) {
                x %= int(image.width);
                if (x < 0) x += int(image.width);
            } else if (address_u == Address::Mirror) {
                const int w = int(image.width);
                int ax = x % (w * 2);
                if (ax < 0) ax += w * 2;
                x = ax < w ? ax : w * 2 - 1 - ax;
            } else {
                x = std::clamp(x, 0, int(image.width) - 1);
            }
            if (address_v_used == Address::Repeat) {
                y %= int(image.height);
                if (y < 0) y += int(image.height);
            } else if (address_v_used == Address::Mirror) {
                const int h = int(image.height);
                int ay = y % (h * 2);
                if (ay < 0) ay += h * 2;
                y = ay < h ? ay : h * 2 - 1 - ay;
            } else {
                y = std::clamp(y, 0, int(image.height) - 1);
            }
            return read_pixel(image, u32(x), u32(y));
        };
        const RGBA a = fetch(x0, y0);
        const RGBA b = fetch(x0 + 1, y0);
        const RGBA c = fetch(x0, y0 + 1);
        const RGBA d = fetch(x0 + 1, y0 + 1);
        return {mixf(mixf(a.r, b.r, tx), mixf(c.r, d.r, tx), ty),
                mixf(mixf(a.g, b.g, tx), mixf(c.g, d.g, tx), ty),
                mixf(mixf(a.b, b.b, tx), mixf(c.b, d.b, tx), ty),
                mixf(mixf(a.a, b.a, tx), mixf(c.a, d.a, tx), ty)};
    }

    RGBA arg(int value, const RGBA& t, const Vertex& v, const RGBA& factor) const {
        RGBA c;
        switch (value & 15) {
            case 1: c = t; break;
            case 2: c = factor; break;
            case 3: c = v.specular; break;
            default: c = v.color; break;
        }
        if (value & 16) {
            c = {1 - c.r, 1 - c.g, 1 - c.b, 1 - c.a};
        }
        if (value & 32) {
            c = {c.a, c.a, c.a, c.a};
        }
        return c;
    }

    RGBA op(int mode, const RGBA& a, const RGBA& b, const RGBA& t,
            const Vertex& v) const {
        switch (mode) {
            case 1: return a;
            case 2: return b;
            case 3: return {a.r * b.r, a.g * b.g, a.b * b.b, a.a * b.a};
            case 4: return {a.r * b.r * 2, a.g * b.g * 2, a.b * b.b * 2,
                            a.a * b.a * 2};
            case 5: return {a.r * b.r * 4, a.g * b.g * 4, a.b * b.b * 4,
                            a.a * b.a * 4};
            case 6: return {a.r + b.r, a.g + b.g, a.b + b.b, a.a + b.a};
            case 7: return {a.r + b.r - 0.5f, a.g + b.g - 0.5f,
                            a.b + b.b - 0.5f, a.a + b.a - 0.5f};
            case 8: return {(a.r + b.r - 0.5f) * 2, (a.g + b.g - 0.5f) * 2,
                            (a.b + b.b - 0.5f) * 2, (a.a + b.a - 0.5f) * 2};
            case 9: return {a.r - b.r, a.g - b.g, a.b - b.b, a.a - b.a};
            case 10: return {a.r + b.r * (1 - a.r), a.g + b.g * (1 - a.g),
                             a.b + b.b * (1 - a.b), a.a + b.a * (1 - a.a)};
            case 11: return {mixf(b.r, a.r, v.color.a), mixf(b.g, a.g, v.color.a),
                             mixf(b.b, a.b, v.color.a), mixf(b.a, a.a, v.color.a)};
            case 12: return {mixf(b.r, a.r, t.a), mixf(b.g, a.g, t.a),
                             mixf(b.b, a.b, t.a), mixf(b.a, a.a, t.a)};
            case 13: return {mixf(b.r, a.r, v.specular.a), mixf(b.g, a.g, v.specular.a),
                             mixf(b.b, a.b, v.specular.a), mixf(b.a, a.a, v.specular.a)};
            case 14: return {a.r + b.r * (1 - t.a), a.g + b.g * (1 - t.a),
                             a.b + b.b * (1 - t.a), a.a + b.a * (1 - t.a)};
            case 15: return {mixf(b.r, a.r, v.color.a), mixf(b.g, a.g, v.color.a),
                             mixf(b.b, a.b, v.color.a), mixf(b.a, a.a, v.color.a)};
            default: return v.color;
        }
    }

    RGBA combine(const Vertex& v, const RGBA& texel, const RGBA& factor) const {
        if (texture_ == 0 || texture_image_ == nullptr) {
            return v.color;
        }
        RGBA c;
        if (state_.color.operation != ColorOperation::Disabled) {
            c = op(int(state_.color.operation),
                   arg(int(state_.color.first.source) |
                           (state_.color.first.complement ? 16 : 0) |
                           (state_.color.first.alphaOnly ? 32 : 0),
                       texel, v, factor),
                   arg(int(state_.color.second.source) |
                           (state_.color.second.complement ? 16 : 0) |
                           (state_.color.second.alphaOnly ? 32 : 0),
                       texel, v, factor),
                   texel, v);
        } else {
            c = v.color;
        }
        if (state_.alpha.operation != ColorOperation::Disabled) {
            c.a = op(int(state_.alpha.operation),
                     arg(int(state_.alpha.first.source) |
                             (state_.alpha.first.complement ? 16 : 0) |
                             (state_.alpha.first.alphaOnly ? 32 : 0),
                         texel, v, factor),
                     arg(int(state_.alpha.second.source) |
                             (state_.alpha.second.complement ? 16 : 0) |
                             (state_.alpha.second.alphaOnly ? 32 : 0),
                         texel, v, factor),
                     texel, v)
                      .a;
        } else {
            c.a = v.color.a;
        }
        c.r = clamp01(c.r);
        c.g = clamp01(c.g);
        c.b = clamp01(c.b);
        c.a = clamp01(c.a);
        return c;
    }

    bool depth_test(u32 x, u32 y, float z) const {
        if (!state_.depthTest || depth_.empty() ||
            state_.depthCompare == Compare::Always) {
            return true;
        }
        const u16 stored = depth_[std::size_t(y) * depth_width_ + x];
        const u16 next = u16(clamp01(z) * 65535.0f + 0.5f);
        switch (state_.depthCompare) {
            case Compare::Never: return false;
            case Compare::Less: return next < stored;
            case Compare::Equal: return next == stored;
            case Compare::LessEqual: return next <= stored;
            case Compare::Greater: return next > stored;
            case Compare::NotEqual: return next != stored;
            case Compare::GreaterEqual: return next >= stored;
            case Compare::Always:
            default: return true;
        }
    }

    void write_depth(u32 x, u32 y, float z) {
        if (state_.depthWrite && state_.depthTest && !depth_.empty()) {
            depth_[std::size_t(y) * depth_width_ + x] =
                u16(clamp01(z) * 65535.0f + 0.5f);
        }
    }

    float blend_factor(BlendFactor factor, const RGBA& src, const RGBA& dst) const {
        switch (factor) {
            case BlendFactor::Zero: return 0;
            case BlendFactor::One: return 1;
            case BlendFactor::SourceColor: return 0;  // handled per channel
            case BlendFactor::InverseSourceColor: return 0;
            case BlendFactor::SourceAlpha: return src.a;
            case BlendFactor::InverseSourceAlpha: return 1 - src.a;
            case BlendFactor::DestinationAlpha: return dst.a;
            case BlendFactor::InverseDestinationAlpha: return 1 - dst.a;
            case BlendFactor::DestinationColor: return 0;
            case BlendFactor::InverseDestinationColor: return 0;
            case BlendFactor::SourceAlphaSaturate:
                return std::min(src.a, 1 - dst.a);
            default: return 1;
        }
    }

    float blend_channel(BlendFactor factor, float src, float dst, const RGBA& s,
                        const RGBA& d) const {
        switch (factor) {
            case BlendFactor::SourceColor: return src;
            case BlendFactor::InverseSourceColor: return 1 - src;
            case BlendFactor::DestinationColor: return dst;
            case BlendFactor::InverseDestinationColor: return 1 - dst;
            default: return blend_factor(factor, s, d);
        }
    }

    void blend(u32 x, u32 y, const RGBA& color) {
        if (!state_.blend) {
            write_pixel(target_->image, x, y, color);
            return;
        }
        if (target_->image.format == 22 &&
            state_.blendEquation == BlendEquation::Add &&
            state_.sourceBlend == BlendFactor::SourceAlpha &&
            (state_.destinationBlend == BlendFactor::InverseSourceAlpha ||
             state_.destinationBlend == BlendFactor::One)) {
            const u32 alpha = u32(clamp01(color.a) * 255.0f + 0.5f);
            const u32 red = u32(clamp01(color.r) * 255.0f + 0.5f);
            const u32 green = u32(clamp01(color.g) * 255.0f + 0.5f);
            const u32 blue = u32(clamp01(color.b) * 255.0f + 0.5f);
            u8* pixel = target_->image.pixels.data() +
                        (std::size_t(y) * target_->image.width + x) * 4;
            if (state_.destinationBlend == BlendFactor::InverseSourceAlpha) {
                const u32 inverse = 255 - alpha;
                pixel[0] = u8((blue * alpha + pixel[0] * inverse + 127) / 255);
                pixel[1] = u8((green * alpha + pixel[1] * inverse + 127) / 255);
                pixel[2] = u8((red * alpha + pixel[2] * inverse + 127) / 255);
            } else {
                pixel[0] = u8(std::min<u32>(255, pixel[0] + (blue * alpha + 127) / 255));
                pixel[1] = u8(std::min<u32>(255, pixel[1] + (green * alpha + 127) / 255));
                pixel[2] = u8(std::min<u32>(255, pixel[2] + (red * alpha + 127) / 255));
            }
            pixel[3] = 255;
            return;
        }
        const RGBA dst = read_pixel(target_->image, x, y);
        const float sa = blend_channel(state_.sourceBlend, color.r, dst.r, color, dst);
        const float sb = blend_channel(state_.sourceBlend, color.g, dst.g, color, dst);
        const float sc = blend_channel(state_.sourceBlend, color.b, dst.b, color, dst);
        const float sd = blend_channel(state_.sourceBlend, color.a, dst.a, color, dst);
        const float da = blend_channel(state_.destinationBlend, color.r, dst.r, color, dst);
        const float db = blend_channel(state_.destinationBlend, color.g, dst.g, color, dst);
        const float dc = blend_channel(state_.destinationBlend, color.b, dst.b, color, dst);
        const float dd = blend_channel(state_.destinationBlend, color.a, dst.a, color, dst);
        RGBA out;
        auto equation = [&](float s, float d) {
            switch (state_.blendEquation) {
                case BlendEquation::Subtract: return s - d;
                case BlendEquation::ReverseSubtract: return d - s;
                case BlendEquation::Minimum: return std::min(s, d);
                case BlendEquation::Maximum: return std::max(s, d);
                case BlendEquation::Add:
                default: return s + d;
            }
        };
        out.r = clamp01(equation(color.r * sa, dst.r * da));
        out.g = clamp01(equation(color.g * sb, dst.g * db));
        out.b = clamp01(equation(color.b * sc, dst.b * dc));
        out.a = clamp01(equation(color.a * sd, dst.a * dd));
        write_pixel(target_->image, x, y, out);
    }

    void point(const Vertex& v) {
        if (v.w < 0) return;
        const int x = int(std::floor(v.x));
        const int y = int(std::floor(v.y));
        if (x < 0 || y < 0 || x >= int(target_->image.width) ||
            y >= int(target_->image.height)) {
            return;
        }
        if (!depth_test(u32(x), u32(y), v.z)) return;
        RGBA c = texture_ == 0 ? v.color : combine(v, {}, factor_);
        blend(u32(x), u32(y), c);
        write_depth(u32(x), u32(y), v.z);
    }

    void line(const Vertex& a, const Vertex& b) {
        if (a.w < 0 || b.w < 0) return;
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const int steps = int(std::max(std::fabs(dx), std::fabs(dy))) + 1;
        for (int i = 0; i <= steps; ++i) {
            const float t = steps > 0 ? float(i) / float(steps) : 0;
            Vertex v;
            v.x = mixf(a.x, b.x, t);
            v.y = mixf(a.y, b.y, t);
            v.z = mixf(a.z, b.z, t);
            v.w = 1;
            v.u = mixf(a.u, b.u, t);
            v.v = mixf(a.v, b.v, t);
            v.fog = mixf(a.fog, b.fog, t);
            v.color = {mixf(a.color.r, b.color.r, t), mixf(a.color.g, b.color.g, t),
                       mixf(a.color.b, b.color.b, t), mixf(a.color.a, b.color.a, t)};
            v.specular = a.specular;
            point(v);
        }
    }

    bool fast_screen_rect(const Vertex& a, const Vertex& b, const Vertex& c,
                          const Vertex& d) {
        wait_ppa();
        if (target_->image.format != 22 || state_.cull != Cull::None ||
            state_.color.operation != ColorOperation::First ||
            state_.alpha.operation != ColorOperation::First ||
            state_.color.first.source != ArgumentSource::Diffuse ||
            state_.alpha.first.source != ArgumentSource::Diffuse ||
            state_.color.first.complement || state_.alpha.first.complement ||
            state_.color.first.alphaOnly || state_.alpha.first.alphaOnly ||
            !state_.blend || state_.blendEquation != BlendEquation::Add ||
            state_.sourceBlend != BlendFactor::SourceAlpha ||
            (state_.destinationBlend != BlendFactor::InverseSourceAlpha &&
             state_.destinationBlend != BlendFactor::One) ||
            (state_.depthTest && state_.depthCompare != Compare::Always) ||
            (state_.alphaTest && state_.alphaCompare != Compare::GreaterEqual)) {
            return false;
        }
        auto same_color = [](const RGBA& x, const RGBA& y) {
            return x.r == y.r && x.g == y.g && x.b == y.b && x.a == y.a;
        };
        if (a.w != 1.0f || b.w != 1.0f || c.w != 1.0f || d.w != 1.0f ||
            a.z != b.z || a.z != c.z || a.z != d.z ||
            !same_color(a.color, b.color) || !same_color(a.color, c.color) ||
            !same_color(a.color, d.color) || b.y != a.y || c.x != a.x ||
            d.x != b.x || d.y != c.y || b.x <= a.x || c.y <= a.y) {
            return false;
        }
        const int minx = std::max(0, int(std::ceil(a.x - 0.5f)));
        const int maxx = std::min(int(target_->image.width) - 1,
                                  int(std::ceil(b.x - 0.5f)) - 1);
        const int miny = std::max(0, int(std::ceil(a.y - 0.5f)));
        const int maxy = std::min(int(target_->image.height) - 1,
                                  int(std::ceil(c.y - 0.5f)) - 1);
        const u32 alpha = u32(clamp01(a.color.a) * 255.0f + 0.5f);
        const u32 red = u32(clamp01(a.color.r) * 255.0f + 0.5f);
        const u32 green = u32(clamp01(a.color.g) * 255.0f + 0.5f);
        const u32 blue = u32(clamp01(a.color.b) * 255.0f + 0.5f);
        if (state_.alphaTest && alpha < (state_.alphaReference & 255)) return true;
        const u16 depth = u16(clamp01(a.z) * 65535.0f + 0.5f);
        for (int y = miny; y <= maxy; ++y) {
            for (int x = minx; x <= maxx; ++x) {
#if CONFIG_TH08_AUTOSTART
                ++g_candidate_pixels;
#endif
                u8* output = target_->image.pixels.data() +
                             (std::size_t(y) * target_->image.width + u32(x)) * 4;
                if (state_.destinationBlend == BlendFactor::InverseSourceAlpha) {
                    const u32 inverse = 255 - alpha;
                    output[0] = u8(div255(blue * alpha + output[0] * inverse));
                    output[1] = u8(div255(green * alpha + output[1] * inverse));
                    output[2] = u8(div255(red * alpha + output[2] * inverse));
                } else {
                    output[0] = u8(std::min<u32>(255, output[0] + div255(blue * alpha)));
                    output[1] = u8(std::min<u32>(255, output[1] + div255(green * alpha)));
                    output[2] = u8(std::min<u32>(255, output[2] + div255(red * alpha)));
                }
                output[3] = 255;
                if (state_.depthTest && state_.depthWrite && !depth_.empty()) {
                    depth_[std::size_t(y) * depth_width_ + u32(x)] = depth;
                }
            }
        }
        return true;
    }

    bool hardware_quad(const Vertex& a, const Vertex& b, const Vertex& c,
                       const TexturePixels* image, int minx, int maxx,
                       int miny, int maxy, float du, float dv, u32 alpha,
                       u32 red, u32 green, u32 blue) {
        const int width = maxx - minx + 1;
        const int height = maxy - miny + 1;
        u32 fail = 0;
        if (!kUsePpaBlend) return false;
        if (g_ppa_blend == nullptr || image->format != 21) fail |= 1;
        if (red != 255 || green != 255 || blue != 255 || alpha == 0 ||
            state_.destinationBlend != BlendFactor::InverseSourceAlpha) fail |= 2;
        const int min_area = (native_call_ || replaying_) ? 16 : 256;
        if (width * height < min_area || du <= 0 || dv <= 0) fail |= 4;
        // PPA's per-pixel alpha blending already covers the renderer's alpha
        // test use case; do not reject text just for carrying that state.
#if CONFIG_TH08_AUTOSTART
        ++g_hw_attempts;
        g_hw_failmask |= fail;
#endif
        if (fail != 0) {
            return false;
        }
        const int source_x = int(std::lround(a.u * float(image->width)));
        const int source_y = int(std::lround(a.v * float(image->height)));
        const int source_width = int(std::lround((b.u - a.u) * float(image->width)));
        const int source_height = int(std::lround((c.v - a.v) * float(image->height)));
        if (source_x < 0 || source_y < 0 || source_width <= 0 || source_height <= 0 ||
            source_x + source_width > int(image->width) ||
            source_y + source_height > int(image->height)) {
#if CONFIG_TH08_AUTOSTART
            g_hw_failmask |= 16;
#endif
            return false;
        }
        const void* foreground = image->pixels.data();
        if (source_width != width || source_height != height) {
            if (g_ppa_srm == nullptr || width * height > int(kPpaScratchPixels)) {
#if CONFIG_TH08_AUTOSTART
                g_hw_failmask |= 64;
#endif
                return false;
            }
            // The scratch surface is shared: never overwrite it while a queued
            // blend still reads the previous scaled sprite.
            wait_ppa();
            if (g_ppa_scratch == nullptr) {
                g_ppa_scratch = static_cast<u8*>(heap_caps_aligned_alloc(
                    64, kPpaScratchPixels * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
                if (g_ppa_scratch == nullptr) {
                    return false;
                }
            }
            ppa_srm_oper_config_t scale = {};
            scale.in.buffer = image->pixels.data();
            scale.in.pic_w = image->width;
            scale.in.pic_h = image->height;
            scale.in.block_w = source_width;
            scale.in.block_h = source_height;
            scale.in.block_offset_x = source_x;
            scale.in.block_offset_y = source_y;
            scale.in.srm_cm = PPA_SRM_COLOR_MODE_ARGB8888;
            scale.out.buffer = g_ppa_scratch;
            scale.out.buffer_size = kPpaScratchPixels * 4;
            scale.out.pic_w = width;
            scale.out.pic_h = height;
            scale.out.srm_cm = PPA_SRM_COLOR_MODE_ARGB8888;
            scale.scale_x = float(width) / float(source_width);
            scale.scale_y = float(height) / float(source_height);
            scale.mode = PPA_TRANS_MODE_BLOCKING;
            if (ppa_do_scale_rotate_mirror(g_ppa_srm, &scale) != ESP_OK) {
                return false;
            }
            foreground = g_ppa_scratch;
        }
        ppa_blend_oper_config_t config = {};
        config.in_bg.buffer = target_->image.pixels.data();
        config.in_bg.pic_w = target_->image.width;
        config.in_bg.pic_h = target_->image.height;
        config.in_bg.block_w = width;
        config.in_bg.block_h = height;
        config.in_bg.block_offset_x = minx;
        config.in_bg.block_offset_y = miny;
        config.in_bg.blend_cm = PPA_BLEND_COLOR_MODE_ARGB8888;
        config.in_fg.buffer = foreground;
        config.in_fg.pic_w = image->width;
        config.in_fg.pic_h = image->height;
        config.in_fg.block_w = width;
        config.in_fg.block_h = height;
        config.in_fg.block_offset_x = source_x;
        config.in_fg.block_offset_y = source_y;
        config.in_fg.blend_cm = PPA_BLEND_COLOR_MODE_ARGB8888;
        config.out.buffer = target_->image.pixels.data();
        config.out.buffer_size = target_->image.pixels.size();
        config.out.pic_w = target_->image.width;
        config.out.pic_h = target_->image.height;
        config.out.block_offset_x = minx;
        config.out.block_offset_y = miny;
        config.out.blend_cm = PPA_BLEND_COLOR_MODE_ARGB8888;
        if (alpha < 255) {
            config.fg_alpha_update_mode = PPA_ALPHA_SCALE;
            config.fg_alpha_scale_ratio = float(alpha) / 255.0f;
        }
        config.mode = PPA_TRANS_MODE_BLOCKING;
#if CONFIG_TH08_AUTOSTART
        g_candidate_pixels += u32(width * height);
#endif
        ++g_ppa_submitted;
        esp_err_t hardware_err = ppa_do_blend(g_ppa_blend, &config);
        if (hardware_err != ESP_OK) {
            --g_ppa_submitted;
        }
        if (hardware_err == ESP_FAIL) {
            wait_ppa();
            ++g_ppa_submitted;
            hardware_err = ppa_do_blend(g_ppa_blend, &config);
            if (hardware_err != ESP_OK) {
                --g_ppa_submitted;
            }
        }
#if CONFIG_TH08_AUTOSTART
        if (hardware_err != ESP_OK) {
            g_hw_error = u32(hardware_err);
            g_hw_failmask |= 32;
            static bool logged_error = false;
            if (!logged_error) {
                logged_error = true;
                ESP_LOGE(TAG, "PPA blend error: %s", esp_err_to_name(hardware_err));
            }
        }
        g_hw_calls += hardware_err == ESP_OK ? 1 : 0;
#endif
        return hardware_err == ESP_OK;
    }

    bool fast_screen_quad(const Vertex& a, const Vertex& b, const Vertex& c,
                          const Vertex& d) {
#if CONFIG_TH08_AUTOSTART
        ++g_fast_calls;
#endif
        const TexturePixels* image = texture_image_;
        if (image == nullptr || (image->format != 26 && image->format != 21) ||
            target_->image.format != 22 ||
            state_.cull != Cull::None || state_.minFilter != Filter::Linear ||
            (state_.addressU != Address::Repeat && state_.addressU != Address::Clamp) ||
            (state_.addressV != Address::Repeat && state_.addressV != Address::Clamp) ||
            state_.color.operation != ColorOperation::Multiply ||
            state_.alpha.operation != ColorOperation::Multiply ||
            state_.color.first.source != ArgumentSource::Texture ||
            state_.color.second.source != ArgumentSource::Diffuse ||
            state_.alpha.first.source != ArgumentSource::Texture ||
            state_.alpha.second.source != ArgumentSource::Diffuse ||
            state_.color.first.complement || state_.color.second.complement ||
            state_.alpha.first.complement || state_.alpha.second.complement ||
            state_.color.first.alphaOnly || state_.color.second.alphaOnly ||
            state_.alpha.first.alphaOnly || state_.alpha.second.alphaOnly ||
            state_.textureFactor != 0xffffffff || !state_.blend ||
            state_.blendEquation != BlendEquation::Add ||
            state_.sourceBlend != BlendFactor::SourceAlpha ||
            (state_.destinationBlend != BlendFactor::InverseSourceAlpha &&
             state_.destinationBlend != BlendFactor::One) ||
            (state_.depthTest && state_.depthCompare != Compare::Always) ||
            (state_.alphaTest && state_.alphaCompare != Compare::GreaterEqual)) {
            return false;
        }
        auto same_color = [](const RGBA& x, const RGBA& y) {
            return x.r == y.r && x.g == y.g && x.b == y.b && x.a == y.a;
        };
        if (a.w != 1.0f || b.w != 1.0f || c.w != 1.0f || d.w != 1.0f ||
            a.z != b.z || a.z != c.z || a.z != d.z ||
            !same_color(a.color, b.color) || !same_color(a.color, c.color) ||
            !same_color(a.color, d.color) || b.y != a.y || c.x != a.x ||
            d.x != b.x || d.y != c.y || b.x <= a.x || c.y <= a.y ||
            c.u != a.u || d.u != b.u || b.v != a.v || d.v != c.v) {
            return false;
        }
        const int minx = std::max(0, int(std::ceil(a.x - 0.5f)));
        const int maxx = std::min(int(target_->image.width) - 1,
                                  int(std::ceil(b.x - 0.5f)) - 1);
        const int miny = std::max(0, int(std::ceil(a.y - 0.5f)));
        const int maxy = std::min(int(target_->image.height) - 1,
                                  int(std::ceil(c.y - 0.5f)) - 1);
        if (minx > maxx || miny > maxy) return true;

        const float du = (b.u - a.u) / (b.x - a.x);
        const float dv = (c.v - a.v) / (c.y - a.y);
        const u32 diffuse_alpha = u32(clamp01(a.color.a) * 255.0f + 0.5f);
        const u32 diffuse_red = u32(clamp01(a.color.r) * 255.0f + 0.5f);
        const u32 diffuse_green = u32(clamp01(a.color.g) * 255.0f + 0.5f);
        const u32 diffuse_blue = u32(clamp01(a.color.b) * 255.0f + 0.5f);
        if (hardware_quad(a, b, c, image, minx, maxx, miny, maxy, du, dv,
                          diffuse_alpha, diffuse_red, diffuse_green, diffuse_blue)) {
            return true;
        }
        wait_ppa();
        const u16 depth = u16(clamp01(a.z) * 65535.0f + 0.5f);
        auto texel = [&](int x, int y) {
            auto address = [](int value, int limit, Address mode) {
                if (mode == Address::Repeat) {
                    value %= limit;
                    if (value < 0) value += limit;
                    return value;
                }
                return std::clamp(value, 0, limit - 1);
            };
            x = address(x, int(image->width), state_.addressU);
            y = address(y, int(image->height), state_.addressV);
            if (image->format == 21) {
                const u8* source = image->pixels.data() +
                                   (std::size_t(y) * image->width + u32(x)) * 4;
                return (u32(source[3]) << 24) | (u32(source[2]) << 16) |
                       (u32(source[1]) << 8) | u32(source[0]);
            }
            u16 pixel = 0;
            const u8* source = image->pixels.data() +
                               (std::size_t(y) * image->width + u32(x)) * 2;
            std::memcpy(&pixel, source, 2);
            const u32 alpha = ((pixel >> 12) & 15) * 17;
            const u32 red = ((pixel >> 8) & 15) * 17;
            const u32 green = ((pixel >> 4) & 15) * 17;
            const u32 blue = (pixel & 15) * 17;
            return (alpha << 24) | (red << 16) | (green << 8) | blue;
        };
        auto interpolate = [](u32 p00, u32 p10, u32 p01, u32 p11, u32 shift,
                              u32 tx, u32 ty) {
            const u32 ix = 256 - tx, iy = 256 - ty;
            const u32 value = (((p00 >> shift) & 255) * ix * iy +
                               ((p10 >> shift) & 255) * tx * iy +
                               ((p01 >> shift) & 255) * ix * ty +
                               ((p11 >> shift) & 255) * tx * ty + 32768) >> 16;
            return value;
        };
        for (int y = miny; y <= maxy; ++y) {
            float v = a.v + (float(y) + 0.5f - a.y) * dv;
            if (v < 0.0f || v >= 1.0f) {
                v = state_.addressV == Address::Repeat ? v - std::floor(v) : clamp01(v);
            }
            const int y0 = std::clamp(int(v * float(image->height)), 0, int(image->height) - 1);
            for (int x = minx; x <= maxx; ++x) {
#if CONFIG_TH08_AUTOSTART
                ++g_candidate_pixels;
#endif
                float u = a.u + (float(x) + 0.5f - a.x) * du;
                if (u < 0.0f || u >= 1.0f) {
                    u = state_.addressU == Address::Repeat ? u - std::floor(u) : clamp01(u);
                }
                const int x0 = std::clamp(int(u * float(image->width)), 0, int(image->width) - 1);
                const u32 pixel = texel(x0, y0);
                const u32 alpha = div255((pixel >> 24) * diffuse_alpha);
                if (state_.alphaTest && alpha < (state_.alphaReference & 255)) continue;
                const u32 red = div255(((pixel >> 16) & 255) * diffuse_red);
                const u32 green = div255(((pixel >> 8) & 255) * diffuse_green);
                const u32 blue = div255((pixel & 255) * diffuse_blue);
                u8* output = target_->image.pixels.data() +
                             (std::size_t(y) * target_->image.width + u32(x)) * 4;
                if (state_.destinationBlend == BlendFactor::InverseSourceAlpha) {
                    const u32 inverse = 255 - alpha;
                    output[0] = u8(div255(blue * alpha + output[0] * inverse));
                    output[1] = u8(div255(green * alpha + output[1] * inverse));
                    output[2] = u8(div255(red * alpha + output[2] * inverse));
                } else {
                    output[0] = u8(std::min<u32>(255, output[0] + div255(blue * alpha)));
                    output[1] = u8(std::min<u32>(255, output[1] + div255(green * alpha)));
                    output[2] = u8(std::min<u32>(255, output[2] + div255(red * alpha)));
                }
                output[3] = 255;
                if (state_.depthTest && state_.depthWrite && !depth_.empty()) {
                    depth_[std::size_t(y) * depth_width_ + u32(x)] = depth;
                }
            }
        }
        return true;
    }

    void triangle(Vertex a, Vertex b, Vertex c) {
        if (a.w < 0 || b.w < 0 || c.w < 0) {
            return;
        }
        if (state_.cull != Cull::None) {
            const float area = edge(a.x, a.y, b.x, b.y, c.x, c.y);
            if ((state_.cull == Cull::Back && area > 0) ||
                (state_.cull == Cull::Front && area < 0)) {
                return;
            }
        }
        float area = edge(a.x, a.y, b.x, b.y, c.x, c.y);
        if (std::fabs(area) < 1e-6f) {
            return;
        }
        if (area < 0) {
            std::swap(b, c);
            area = -area;
        }
        const int minx = std::max(0, int(std::floor(std::min({a.x, b.x, c.x}))));
        const int maxx = std::min(int(target_->image.width) - 1,
                                  int(std::ceil(std::max({a.x, b.x, c.x}))));
        const int miny = std::max(0, int(std::floor(std::min({a.y, b.y, c.y}))));
        const int maxy = std::min(int(target_->image.height) - 1,
                                  int(std::ceil(std::max({a.y, b.y, c.y}))));
        if (minx > maxx || miny > maxy) {
            return;
        }
        const float inv = 1.0f / area;
        const float aw = a.w != 0 ? 1.0f / a.w : 1;
        const float bw = b.w != 0 ? 1.0f / b.w : 1;
        const float cw = c.w != 0 ? 1.0f / c.w : 1;
        const RGBA factor = factor_;
        const TexturePixels* image = texture_image_;
        const bool textured = image != nullptr && texture_ != 0;
        for (int y = miny; y <= maxy; ++y) {
            const float py = float(y) + 0.5f;
            for (int x = minx; x <= maxx; ++x) {
#if CONFIG_TH08_AUTOSTART
                ++g_candidate_pixels;
#endif
                const float px = float(x) + 0.5f;
                const float w0 = edge(b.x, b.y, c.x, c.y, px, py) * inv;
                const float w1 = edge(c.x, c.y, a.x, a.y, px, py) * inv;
                const float w2 = edge(a.x, a.y, b.x, b.y, px, py) * inv;
                if (w0 < 0 || w1 < 0 || w2 < 0) {
                    continue;
                }
                const float z = w0 * a.z + w1 * b.z + w2 * c.z;
                if (!depth_test(u32(x), u32(y), z)) {
                    continue;
                }
                Vertex v;
                v.w = 1;
                v.z = z;
                const float iw = w0 * aw + w1 * bw + w2 * cw;
                const float invw = iw != 0 ? 1.0f / iw : 0;
                v.u = (w0 * a.u * aw + w1 * b.u * bw + w2 * c.u * cw) * invw;
                v.v = (w0 * a.v * aw + w1 * b.v * bw + w2 * c.v * cw) * invw;
                v.color = {w0 * a.color.r + w1 * b.color.r + w2 * c.color.r,
                           w0 * a.color.g + w1 * b.color.g + w2 * c.color.g,
                           w0 * a.color.b + w1 * b.color.b + w2 * c.color.b,
                           w0 * a.color.a + w1 * b.color.a + w2 * c.color.a};
                v.specular = {w0 * a.specular.r + w1 * b.specular.r + w2 * c.specular.r,
                              w0 * a.specular.g + w1 * b.specular.g + w2 * c.specular.g,
                              w0 * a.specular.b + w1 * b.specular.b + w2 * c.specular.b,
                              w0 * a.specular.a + w1 * b.specular.a + w2 * c.specular.a};
                v.fog = w0 * a.fog + w1 * b.fog + w2 * c.fog;
                RGBA texel{1, 1, 1, 1};
                if (textured) {
                    texel = texture_texel(*image, v.u, v.v, state_.minFilter,
                                          state_.addressU, state_.addressV);
                }
                RGBA color = combine(v, texel, factor);
                if (state_.alphaTest) {
                    const int alpha = int(std::floor(color.a * 255.0f + 0.5f));
                    const int ref = int(state_.alphaReference) & 255;
                    bool pass = true;
                    switch (state_.alphaCompare) {
                        case Compare::Never: pass = false; break;
                        case Compare::Less: pass = alpha < ref; break;
                        case Compare::Equal: pass = alpha == ref; break;
                        case Compare::LessEqual: pass = alpha <= ref; break;
                        case Compare::Greater: pass = alpha > ref; break;
                        case Compare::NotEqual: pass = alpha != ref; break;
                        case Compare::GreaterEqual: pass = alpha >= ref; break;
                        case Compare::Always: pass = true; break;
                    }
                    if (!pass) continue;
                }
                if (state_.fog && v.fog < 1.0f) {
                    const RGBA fog = from_d3d(state_.fogColor);
                    const float f = clamp01(v.fog);
                    color.r = mixf(fog.r, color.r, f);
                    color.g = mixf(fog.g, color.g, f);
                    color.b = mixf(fog.b, color.b, f);
                }
                blend(u32(x), u32(y), color);
                write_depth(u32(x), u32(y), z);
            }
        }
    }

    PipelineState state_{};
    Viewport viewport_{};
    std::array<Matrix4, 4> matrix_{};
    TextureStore* store_ = nullptr;
    u32 texture_ = 0;
    const TexturePixels* texture_image_ = nullptr;
    u32 back_ = 0;
    TextureRecord* target_ = nullptr;
    TextureRecord world_{};
    TextureRecord* main_target_ = nullptr;
    float render_scale_ = kWorldScale;
    struct UiCommand {
        Primitive primitive;
        VertexFormat format;
        PipelineState state;
        Viewport viewport;
        const TexturePixels* image = nullptr;
        u32 texture = 0;
        u32 count = 0;
        std::vector<u8> bytes;
    };
    std::vector<UiCommand> ui_commands_;
    bool native_call_ = false;
    bool replaying_ = false;
    bool ui_started_ = false;
    const TexturePixels* replay_image_ = nullptr;
    std::vector<u16> depth_;
    u32 depth_width_ = 0, depth_height_ = 0;
    RGBA factor_{1, 1, 1, 1};
};

EspGraphics g_graphics;
}  // namespace

void esp_graphics_bind_store(TextureStore* store) {
    g_graphics.bind_store(store);
    if (g_ppa_blend == nullptr) {
        ppa_client_config_t config = {};
        config.oper_type = PPA_OPERATION_BLEND;
        config.max_pending_trans_num = 8;
        config.data_burst_length = PPA_DATA_BURST_LENGTH_128;
        const esp_err_t err = ppa_register_client(&config, &g_ppa_blend);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "PPA blend init failed: %s", esp_err_to_name(err));
        } else {
            const ppa_event_callbacks_t callbacks = {.on_trans_done = ppa_done_callback};
            ppa_client_register_event_callbacks(g_ppa_blend, &callbacks);
        }
        config.oper_type = PPA_OPERATION_SRM;
        const esp_err_t srm_err = ppa_register_client(&config, &g_ppa_srm);
        if (srm_err != ESP_OK) {
            ESP_LOGE(TAG, "PPA SRM init failed: %s", esp_err_to_name(srm_err));
        }
    }
}

void esp_graphics_set_backbuffer(u32 handle) {
    g_graphics.set_backbuffer(handle);
}

void esp_graphics_begin_frame() {}

void esp_graphics_end_frame() {}

bool esp_graphics_ready() { return g_graphics.ready(); }

ZunGraphics& graphics_device() { return g_graphics; }

}  // namespace th08
