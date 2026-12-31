/**
 * @file dm_session.cpp
 * @brief Display/touch/scheduling glue for the new danmaku engine.
 *
 * The engine itself lives in components/danmaku and knows nothing about
 * LVGL or the panel. This file takes over the panel, feeds 60 Hz ticks and
 * presents the double-buffered RGB565 framebuffer.
 */
#include "danmaku.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "dm_audio.h"
#include "dm_game.h"
#include "dm_save.h"

#include "esp_heap_caps.h"
#include "esp_private/esp_clk.h"
#include "esp_lcd_touch.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "core/api/pod_audio.h"
#include "core/api/pod_config.h"
#include "core/hardware/display.h"
#include "core/hardware/touch.h"
#include "core/ui/apps/app_music.h"
#include "core/ui/lvgl_port.h"
#include "core/ui/ui.h"
#include "core/utils/deep_worker.h"
#include "core/utils/power_service.h"

namespace {

constexpr const char *TAG = "danmaku";
constexpr int kWidth = dm::kScreenW;
constexpr int kHeight = dm::kScreenH;
constexpr size_t kFrameBytes = size_t(kWidth) * kHeight * 2;
constexpr int64_t kTickUs = 16666;
constexpr const char *kSdPackPath = "/sdcard/th08/game_pack.bin";
constexpr const char *kHighScoreKey = "dm_hi";
// Full pack is ~10.4 MB. Allow SD packs up to 14 MB as long as PSRAM can hold
// the file plus a 2 MB reserve for framebuffers / game state; otherwise fall
// back to the embedded pack (which may be smaller on features).
constexpr size_t kMaxSdPackBytes = 14u * 1024u * 1024u;
constexpr size_t kSdPackPsramReserve = 2u * 1024u * 1024u;

std::atomic_bool s_active{false};
std::atomic_bool s_stop{false};
std::atomic_bool s_key_pause{false};
std::atomic_bool s_key_bomb{false};
std::atomic_bool s_key_quit{false};
char s_error[192] = {};

void set_error(const char *text)
{
    std::snprintf(s_error, sizeof(s_error), "%s", text != nullptr ? text : "");
    ESP_LOGE(TAG, "%s", s_error);
}

struct PackView {
    const uint8_t *data = nullptr;
    size_t size = 0;
    void *owned = nullptr;
};

struct StoredConfig {
    int32_t high_score = 0;
    int32_t difficulty = 1;
    int32_t bgm = 70;
    int32_t sfx = 85;
    int32_t touch = 100;
    bool show_fps = false;
};

/* NVS touches flash, and flash writes are illegal from a PSRAM-backed task
 * stack. All config access therefore runs on the internal-stack worker. */
void load_config_worker(void *arg)
{
    StoredConfig *cfg = static_cast<StoredConfig *>(arg);
    cfg->high_score = pod_config_get_int(kHighScoreKey, 0);
    cfg->difficulty = pod_config_get_int("dm_diff", 1);
    cfg->bgm = pod_config_get_int("dm_bgm", 70);
    cfg->sfx = pod_config_get_int("dm_sfx", 85);
    cfg->touch = pod_config_get_int("dm_touch", 100);
    cfg->show_fps = pod_config_get_bool("dm_fps", false);
}

void save_settings_worker(void *arg)
{
    const dm::Settings *st = static_cast<const dm::Settings *>(arg);
    pod_config_set_int("dm_diff", st->difficulty);
    pod_config_set_int("dm_bgm", st->bgm_volume);
    pod_config_set_int("dm_sfx", st->sfx_volume);
    pod_config_set_int("dm_touch", st->touch_speed);
    pod_config_set_bool("dm_fps", st->show_fps);
}

void save_high_worker(void *arg)
{
    const uint32_t value = *static_cast<const uint32_t *>(arg);
    pod_config_set_int(kHighScoreKey, int32_t(value));
}

constexpr const char *kSaveKey = "dm_save";
struct SaveIo {
    uint8_t buf[dm::kSaveBlobBytes];
    size_t len = 0;
};
SaveIo s_save_io;

void load_save_worker(void *arg)
{
    auto *io = static_cast<SaveIo *>(arg);
    io->len = 0;
    size_t len = sizeof(io->buf);
    if (pod_config_get_blob(kSaveKey, io->buf, &len) == ESP_OK && len > 0) {
        io->len = len;
    }
}

void store_save_worker(void *arg)
{
    auto *io = static_cast<SaveIo *>(arg);
    pod_config_set_blob(kSaveKey, io->buf, io->len);
}

void flush_save_to_nvs()
{
    if (!dm::save_dirty()) return;
    const size_t n = dm::save_encode(dm::game_save_data(), s_save_io.buf,
                                     sizeof(s_save_io.buf));
    if (n > 0) {
        s_save_io.len = n;
        if (deep_worker_call(store_save_worker, &s_save_io)) {
            dm::save_clear_dirty();
        }
    }
}

bool load_embedded_pack(PackView &out, const char *reason);

bool load_pack(PackView &out)
{
    FILE *file = std::fopen(kSdPackPath, "rb");
    if (file != nullptr) {
        std::fseek(file, 0, SEEK_END);
        const long length = std::ftell(file);
        std::fseek(file, 0, SEEK_SET);
        const size_t len = length > 0 ? size_t(length) : 0;
        const size_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        const size_t psram_largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
        if (len > 4096 && len <= kMaxSdPackBytes &&
            psram_largest > len + kSdPackPsramReserve &&
            psram_free > len + kSdPackPsramReserve) {
            void *buffer = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
            if (buffer != nullptr) {
                const size_t read = std::fread(buffer, 1, len, file);
                std::fclose(file);
                if (read == len) {
                    out.data = static_cast<const uint8_t *>(buffer);
                    out.size = read;
                    out.owned = buffer;
                    ESP_LOGI(TAG, "pack from SD (%u bytes)", unsigned(read));
                    return true;
                }
                heap_caps_free(buffer);
            } else {
                std::fclose(file);
                ESP_LOGW(TAG, "PSRAM alloc failed for SD pack (%u bytes)", unsigned(len));
            }
        } else {
            std::fclose(file);
            ESP_LOGW(TAG, "skip SD pack (%u bytes): psram free=%u largest=%u",
                     unsigned(len), unsigned(psram_free), unsigned(psram_largest));
        }
    }
    return load_embedded_pack(out, "embedded fallback");
}

bool load_embedded_pack(PackView &out, const char *reason)
{
    size_t embedded_size = 0;
    const unsigned char *embedded = danmaku_embedded_pack(&embedded_size);
    if (embedded != nullptr && embedded_size > 4096) {
        out.data = embedded;
        out.size = embedded_size;
        out.owned = nullptr;
        ESP_LOGI(TAG, "pack from flash (%u bytes, %s)", unsigned(embedded_size), reason);
        return true;
    }
    set_error("缺少游戏资源包：请把 game_pack.bin 放到 /sdcard/th08/");
    return false;
}

struct TouchSample {
    bool down = false;
    float x = 0;
    float y = 0;
};

void poll_touch(esp_lcd_touch_handle_t handle, TouchSample &out)
{
    if (handle == nullptr) {
        out.down = false;
        return;
    }
    esp_lcd_touch_read_data(handle);
    esp_lcd_touch_point_data_t point = {};
    uint8_t count = 0;
    if (esp_lcd_touch_get_data(handle, &point, &count, 1) == ESP_OK &&
        count > 0) {
        out.down = true;
        out.x = float(point.x);
        out.y = float(point.y);
    } else {
        out.down = false;
    }
}

void dump_thumbnail(const uint16_t *frame, int tag)
{
    constexpr int tw = 92;
    constexpr int th = 69;
    std::printf("DM_THUMB tag=%d %dx%d rgb565be\n", tag, tw, th);
    for (int y = 0; y < th; ++y) {
        std::printf("DM_ROW %02d ", y);
        const uint16_t *row = frame + size_t(y * 5 + 2) * kWidth;
        for (int x = 0; x < tw; ++x) {
            std::printf("%04x", unsigned(row[x * 5 + 2]));
        }
        std::printf("\n");
    }
    std::printf("DM_THUMB_END\n");
}

}  // namespace

extern "C" bool danmaku_data_available(char *reason, unsigned reason_size)
{
    if (reason != nullptr && reason_size > 0) reason[0] = '\0';
    FILE *file = std::fopen(kSdPackPath, "rb");
    if (file != nullptr) {
        std::fclose(file);
        if (reason != nullptr && reason_size > 0) {
            std::snprintf(reason, reason_size, "资源包就绪：SD");
        }
        return true;
    }
    size_t size = 0;
    if (danmaku_embedded_pack(&size) != nullptr && size > 4096) {
        if (reason != nullptr && reason_size > 0) {
            std::snprintf(reason, reason_size, "资源包就绪：内置");
        }
        return true;
    }
    if (reason != nullptr && reason_size > 0) {
        std::snprintf(reason, reason_size,
                      "缺少游戏资源包\n请把 game_pack.bin 放到 /sdcard/th08/");
    }
    return false;
}

extern "C" const char *danmaku_last_error(void) { return s_error; }

extern "C" bool danmaku_session_is_active(void)
{
    return s_active.load(std::memory_order_acquire);
}

extern "C" void danmaku_session_request_stop(void)
{
    s_stop.store(true, std::memory_order_release);
}

extern "C" bool danmaku_session_button_event(int event)
{
    if (!s_active.load(std::memory_order_acquire)) return false;
    switch (event) {
        case 0:  // up short
            s_key_pause.store(true, std::memory_order_release);
            return true;
        case 2:  // down short
            s_key_bomb.store(true, std::memory_order_release);
            return true;
        case 1:  // up long
            s_key_quit.store(true, std::memory_order_release);
            return true;
        case 3:  // down long
            s_key_bomb.store(true, std::memory_order_release);
            return true;
        case 4:  // both
            s_key_pause.store(true, std::memory_order_release);
            return true;
        default:
            return false;
    }
}

extern "C" bool danmaku_session_run(void)
{
    if (s_active.exchange(true, std::memory_order_acq_rel)) return false;
    s_stop.store(false, std::memory_order_release);
    s_error[0] = '\0';

    PackView pack;
    if (!load_pack(pack)) {
        s_active.store(false, std::memory_order_release);
        return false;
    }

    pod_audio_pause();
    power_service_set_hold_awake(true);
    lvgl_port_suspend();
    if (!lvgl_port_is_suspended()) {
        set_error("LVGL 挂起失败");
        if (pack.owned != nullptr) heap_caps_free(pack.owned);
        power_service_set_hold_awake(false);
        s_active.store(false, std::memory_order_release);
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(30));

    music_release_covers();

    uint16_t *frames[2] = {};
    for (auto *&frame : frames) {
        frame = static_cast<uint16_t *>(heap_caps_aligned_alloc(
            64, kFrameBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (frame == nullptr) {
            set_error("帧缓冲分配失败（PSRAM 不足）");
            break;
        }
        std::memset(frame, 0, kFrameBytes);
    }

    bool ok = false;
    bool pending = false;
    int front = 0;
    TouchSample touch;
    bool prev_down = false;
    esp_lcd_touch_handle_t touch_handle = touch_get_handle();
    const char *pack_memory = pack.owned != nullptr ? "sd" : "flash";

    bool pack_ready = false;
    if (frames[0] != nullptr && frames[1] != nullptr) {
        pack_ready = dm::game_init(pack.data, pack.size);
        if (!pack_ready && pack.owned != nullptr) {
            ESP_LOGW(TAG, "SD pack init failed; falling back to embedded pack");
            dm::game_shutdown();
            heap_caps_free(pack.owned);
            pack.owned = nullptr;
            pack_memory = "flash";
            if (load_embedded_pack(pack, "after SD init failure")) {
                pack_ready = dm::game_init(pack.data, pack.size);
            }
        }
    }
    if (pack_ready) {
        StoredConfig cfg;
        if (deep_worker_call(load_config_worker, &cfg)) {
            const int32_t saved_high = cfg.high_score;
            if (saved_high > 0) {
                dm::game_set_high_score(uint32_t(saved_high));
            }
            dm::Settings &st = dm::game_settings();
            st.difficulty = uint8_t(cfg.difficulty < 0 ? 0
                                    : (cfg.difficulty > 3 ? 3 : cfg.difficulty));
            st.bgm_volume = uint8_t(cfg.bgm < 0 ? 0 : (cfg.bgm > 100 ? 100 : cfg.bgm));
            st.sfx_volume = uint8_t(cfg.sfx < 0 ? 0 : (cfg.sfx > 100 ? 100 : cfg.sfx));
            st.touch_speed = uint8_t(cfg.touch < 60 ? 60
                                     : (cfg.touch > 160 ? 160 : cfg.touch));
            st.show_fps = cfg.show_fps;
            dm_audio::set_volumes(st.bgm_volume, st.sfx_volume);
        }
        // Load persistent records (scores / spell captures / clears).
        if (deep_worker_call(load_save_worker, &s_save_io) && s_save_io.len > 0) {
            if (dm::save_decode(dm::game_save_data(), s_save_io.buf, s_save_io.len)) {
                ESP_LOGI(TAG, "save loaded from NVS");
            } else {
                ESP_LOGW(TAG, "save blob invalid, starting fresh");
            }
        }
#if CONFIG_TH08_AUTOSTART
        // Unattended builds boot straight into the TH08 title; the title's
        // EXIT button returns to the system UI.
#endif
#if CONFIG_TH08_AUTOSTART
        // One-off micro benchmark to attribute frame time on this board.
        {
            const int64_t b0 = esp_timer_get_time();
            for (int i = 0; i < 5; ++i) {
                std::memset(frames[0], 0, kFrameBytes);
            }
            const int64_t b1 = esp_timer_get_time();
            for (int i = 0; i < 5; ++i) {
                std::memcpy(frames[0], frames[1], kFrameBytes);
            }
            const int64_t b2 = esp_timer_get_time();
            dm::gfx_bind(frames[0]);
            for (int i = 0; i < 5; ++i) {
                dm::gfx_blit(dm::game().assets.bg_screen, 0, 0);
            }
            const int64_t b3 = esp_timer_get_time();
            for (int i = 0; i < 600; ++i) {
                dm::gfx_blit(dm::game().assets.b16[i & 7],
                             (i * 37) % 440, (i * 59) % 440);
            }
            const int64_t b4 = esp_timer_get_time();
            for (int i = 0; i < 10; ++i) {
                dm::gfx_fill_blend(0, 0, kWidth, kHeight,
                                   dm::rgb(0, 0, 0), 160);
            }
            const int64_t b5 = esp_timer_get_time();
            ESP_LOGI(TAG,
                     "bench: cpu=%dMHz memset5=%lldus memcpy5=%lldus bg5=%lldus "
                     "bullet600=%lldus blend10=%lldus",
                     int(esp_clk_cpu_freq() / 1000000),
                     (long long)(b1 - b0), (long long)(b2 - b1),
                     (long long)(b3 - b2), (long long)(b4 - b3),
                     (long long)(b5 - b4));
        }
        const bool audio_ok = dm_audio::start(pack.data, pack.size);
#endif
        display_draw_frame_raw(frames[0], 0, 0, kWidth, kHeight);
        ESP_LOGI(TAG,
                 "start: %dx%d pack=%s psram=%u internal=%u",
                 kWidth, kHeight, pack_memory,
                 unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
                 unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));

        int64_t next_logic = esp_timer_get_time();
        int64_t next_render = next_logic;
        int64_t fps_window = next_logic;
        int frames_since = 0;
        int fps = 0;
        int64_t render_us_sum = 0;
        int64_t wait_us_sum = 0;
        int stat_frames = 0;
        uint32_t total_steps = 0;
        int dump_serial = 0;
        const int64_t loop_start = next_logic;
        uint32_t sfx_seen[dm::SFX_COUNT] = {};
        uint32_t high_saved = dm::game().high_score;
        dm::Mode last_mode = dm::game().mode;

        while (!s_stop.load(std::memory_order_acquire)) {
            const int64_t now = esp_timer_get_time();
            poll_touch(touch_handle, touch);

            dm::Input input;
            input.touch_down = touch.down;
            input.pressed = touch.down && !prev_down;
            input.released = !touch.down && prev_down;
            input.x = touch.x;
            input.y = touch.y;
            input.pause_pressed = s_key_pause.exchange(false);
            input.bomb_pressed = s_key_bomb.exchange(false);
            if (s_key_quit.exchange(false)) s_stop.store(true);
#if CONFIG_TH08_AUTOSTART
            if (dm::game().autoplay && (input.pressed || input.released)) {
                ESP_LOGI(TAG, "touch %s %d,%d", input.pressed ? "down" : "up",
                         int(input.x), int(input.y));
            }
#endif
            prev_down = touch.down;

            int steps = 0;
            while (now >= next_logic && steps < 3) {
                dm::game_update(input);
                input.pressed = false;
                input.released = false;
                input.touch_down = false;
                next_logic += kTickUs;
                steps++;
            }
            total_steps += uint32_t(steps);
            if (now - next_logic > 120000) next_logic = now;

            for (int i = 0; i < dm::SFX_COUNT; ++i) {
                const uint32_t seq = dm::game().sfx_seq[i];
                if (seq != sfx_seen[i]) {
                    sfx_seen[i] = seq;
                    dm_audio::trigger(i);
                }
            }
            dm_audio::set_music(dm::game().mode != dm::Mode::Paused &&
                                dm::game().mode != dm::Mode::Settings);
            {
                static const char *last_track = nullptr;
                const char *want = dm::game_bgm_name();
                if (want != last_track) {
                    last_track = want;
                    dm_audio::set_track(want);
                }
            }

            uint16_t *back = frames[front ^ 1];
            const int64_t render_start = esp_timer_get_time();
            dm::game_render(back);
            const int64_t render_done = esp_timer_get_time();

            const int64_t wait_start = esp_timer_get_time();
            if (pending) {
                display_wait_frame_raw();
                pending = false;
            }
            const int64_t wait_done = esp_timer_get_time();

#if CONFIG_TH08_AUTOSTART
            // One visual snapshot per stage third, only for the autoplay demo
            // (the serial dump blocks the loop for ~1 s).
            const int frame_no = dm::game().frame;
            if (dm::game().autoplay && dump_serial < 3 &&
                ((dump_serial == 0 && frame_no == 200) ||
                 (dump_serial == 1 && frame_no == 1400) ||
                 (dump_serial == 2 && frame_no == 2600))) {
                dump_thumbnail(back, dump_serial);
                dump_serial++;
            }
#endif
            const esp_err_t err =
                display_draw_frame_raw_async(back, 0, 0, kWidth, kHeight);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "draw failed: %s", esp_err_to_name(err));
            }
            pending = true;
            front ^= 1;

            render_us_sum += render_done - render_start;
            wait_us_sum += wait_done - wait_start;
            stat_frames++;
            frames_since++;

            const dm::Mode mode = dm::game().mode;
            if (mode != last_mode &&
                (mode == dm::Mode::Paused || mode == dm::Mode::GameOver ||
                 mode == dm::Mode::Clear || mode == dm::Mode::Title)) {
                if (dm::game().high_score > high_saved) {
                    high_saved = dm::game().high_score;
                    deep_worker_call(save_high_worker, &high_saved);
                }
                flush_save_to_nvs();
            }
            last_mode = mode;

            if (dm::game_exit_requested()) {
                ESP_LOGI(TAG, "quit requested");
                break;
            }

            const int64_t after = esp_timer_get_time();
            if (after - fps_window >= 1000000) {
                fps = frames_since;
                frames_since = 0;
                fps_window = after;
                dm::game().fps_display = fps;
                char summary[1024];
                dm::game_debug_summary(summary, sizeof(summary));
                ESP_LOGI(TAG,
                         "fps=%d render=%lldus wait=%lldus steps=%u %s",
                         fps,
                         static_cast<long long>(render_us_sum / (stat_frames ? stat_frames : 1)),
                         static_cast<long long>(wait_us_sum / (stat_frames ? stat_frames : 1)),
                         unsigned(total_steps), summary);
                render_us_sum = 0;
                wait_us_sum = 0;
                stat_frames = 0;
                total_steps = 0;

            }

            next_render += kTickUs;
            const int64_t sleep_us = next_render - esp_timer_get_time();
            if (sleep_us > 1200) {
                vTaskDelay(pdMS_TO_TICKS(int(sleep_us / 1000)));
            }
            if (esp_timer_get_time() - next_render > 60000) {
                next_render = esp_timer_get_time();
            }
            if (esp_timer_get_time() - loop_start < 0) break;
        }

        if (pending) {
            display_wait_frame_raw();
        }
        if (dm::game().high_score > high_saved) {
            high_saved = dm::game().high_score;
            deep_worker_call(save_high_worker, &high_saved);
        }
        flush_save_to_nvs();
        dm_audio::stop();
        (void)audio_ok;
        ESP_LOGI(TAG, "session end: frames=%d high=%u",
                 dm::game().frame, unsigned(dm::game().high_score));
        ok = true;
    } else if (frames[0] == nullptr || frames[1] == nullptr) {
        set_error("PSRAM 不足，无法创建 460x460 双缓冲");
    } else {
        set_error("资源包解析失败");
    }

    if (pending) display_wait_frame_raw();
    for (auto *&frame : frames) {
        if (frame != nullptr) {
            heap_caps_free(frame);
            frame = nullptr;
        }
    }
    if (pack.owned != nullptr) {
        // Engine sprites point into pack.owned; drop them before freeing.
        dm::game_shutdown();
        heap_caps_free(pack.owned);
        pack.owned = nullptr;
    }
    display_release_raw_cb();

    if (lvgl_port_lock(1000)) {
        lv_obj_invalidate(lv_screen_active());
        lvgl_port_unlock();
    }
    lvgl_port_resume();
    if (lvgl_port_lock(1000)) {
        lv_refr_now(nullptr);
        lvgl_port_unlock();
    }
    power_service_set_hold_awake(false);
    music_background_resume();
    s_active.store(false, std::memory_order_release);
    return ok;
}
