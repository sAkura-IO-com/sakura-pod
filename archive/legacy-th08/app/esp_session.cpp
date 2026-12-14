#include "th08_port.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <cstdio>
#include <memory>

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "core/api/pod_audio.h"
#include "core/hardware/display.h"
#include "core/ui/lvgl_port.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui.h"
#include "core/ui/apps/app_music.h"
#include "core/utils/power_service.h"

#include "esp_graphics.hpp"
#include "esp_host.hpp"
#include "esp_input.hpp"

#include "TouchController.hpp"
#include "BrowserRuntime.hpp"

namespace th08 {
namespace {
constexpr const char* TAG = "th08_session";
std::atomic_bool g_active{false};
std::atomic_bool g_stop{false};
char g_error[192] = {};

void set_error(const char* text) {
    std::snprintf(g_error, sizeof(g_error), "%s", text != nullptr ? text : "");
    ESP_LOGE(TAG, "%s", g_error);
}
}  // namespace
}  // namespace th08

extern "C" bool th08_data_available(char* reason, unsigned reason_size) {
    if (reason != nullptr && reason_size > 0) {
        reason[0] = '\0';
    }
    const auto path = th08::esp_th08_data_path("th08.dat");
    FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        if (reason != nullptr && reason_size > 0) {
            std::snprintf(reason, reason_size,
                          "找不到 th08.dat\n请放到 /sdcard/th08/ 或 /sdcard/");
        }
        return false;
    }
    std::fclose(file);
    if (reason != nullptr && reason_size > 0) {
        std::snprintf(reason, reason_size, "数据已就绪：%s", path.c_str());
    }
    return true;
}

extern "C" const char* th08_last_error(void) { return th08::g_error; }

extern "C" bool th08_session_is_active(void) {
    return th08::g_active.load(std::memory_order_acquire);
}

extern "C" void th08_session_request_stop(void) {
    th08::g_stop.store(true, std::memory_order_release);
}

extern "C" bool th08_session_button_event(int event) {
    if (!th08::g_active.load(std::memory_order_acquire)) {
        return false;
    }
    switch (event) {
        case 0:  // BUTTON_EVENT_UP_SHORT
            th08::esp_input::set_pause();
            return true;
        case 2:  // BUTTON_EVENT_DOWN_SHORT
            th08::esp_input::set_bomb();
            return true;
        case 1:  // BUTTON_EVENT_UP_LONG
        case 3:  // BUTTON_EVENT_DOWN_LONG
        case 4:  // BUTTON_EVENT_BOTH
            th08_session_request_stop();
            return true;
        default:
            return false;
    }
}

extern "C" bool th08_session_run(void) {
    using namespace th08;
    if (g_active.exchange(true, std::memory_order_acq_rel)) {
        return false;
    }
    g_stop.store(false, std::memory_order_release);
    g_error[0] = '\0';

    if (!esp_th08_prepare_storage()) {
        set_error("SD 卡或游戏数据不可用");
        g_active.store(false, std::memory_order_release);
        return false;
    }

    pod_audio_pause();
    power_service_set_hold_awake(true);
    lvgl_port_suspend();
    if (!lvgl_port_is_suspended()) {
        set_error("LVGL 挂起失败，屏幕忙");
        power_service_set_hold_awake(false);
        g_active.store(false, std::memory_order_release);
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(40));

    esp_display_begin();
    auto mem = [](const char* where) {
        ESP_LOGW(TAG, "mem %s psram=%u largest=%u internal=%u", where,
                 unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
                 unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)),
                 unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
    };
    mem("boot");
    ESP_LOGW(TAG, "sizeof BrowserRuntime=%u GameApplication=%u BulletState=%u ItemPoolState=%u",
             unsigned(sizeof(BrowserRuntime)), unsigned(sizeof(GameApplication)),
             unsigned(sizeof(BulletManagerState)), unsigned(sizeof(ItemPoolState)));
    bool ok = false;
    {
        ui_font_release_novel();
        mem("font-release");
        auto runtime = std::make_unique<BrowserRuntime>();
        mem("runtime");
        ESP_LOGW(TAG, "sizes app=%u session=%u textures=%u library=%u renderer=%u chain=%u anim=%u ascii=%u ascii_ctx=%u screen=%u loading=%u stats=%u sup=%u title=%u game=%u results=%u music=%u ending=%u",
                 unsigned(sizeof(runtime->app)), unsigned(sizeof(runtime->app.session)),
                 unsigned(sizeof(runtime->app.textures)), unsigned(sizeof(runtime->app.library)),
                 unsigned(sizeof(runtime->app.renderer)), unsigned(sizeof(runtime->app.chain)),
                 unsigned(sizeof(runtime->app.animations)), unsigned(sizeof(runtime->app.ascii)),
                 unsigned(sizeof(runtime->app.ascii_context)), unsigned(sizeof(runtime->app.screen)),
                 unsigned(sizeof(runtime->app.loading)), unsigned(sizeof(runtime->app.statistics)),
                 unsigned(sizeof(runtime->app.supervisor)), unsigned(sizeof(runtime->app.title)),
                 unsigned(sizeof(GameplayScene)), unsigned(sizeof(runtime->app.results)),
                 unsigned(sizeof(runtime->app.music)), unsigned(sizeof(runtime->app.ending)));
        music_release_covers();
        ui_font_release_novel();
        mem("covers-release");
        auto archive = esp_open_archive();
        ESP_LOGW(TAG, "archive ptr=%p", (void*)archive.get());
        std::printf("TH08 session mounting\n");
        if (!archive) {
            set_error("无法读取 th08.dat");
        } else if (!runtime->mount_archive(std::move(archive))) {
            ESP_LOGE(TAG, "mount_archive returned false");
            set_error("th08.dat 不是有效的 TH08 归档");
        } else {
            mem("mount");
            const u32 music_header[]{0x5641575au, 1, 0x800, 0};
            runtime->put("thbgm.dat",
                         reinterpret_cast<const u8*>(music_header),
                         sizeof(music_header));
            if (!runtime->native_fonts()) {
                set_error("字体表加载失败");
            } else {
                esp_th08_load_saves(*runtime);
                if (!runtime->initialize()) {
                    set_error("TH08 初始化失败（数据/内存）");
                } else {
                    esp_graphics_bind_store(&runtime->app.textures);
                    esp_graphics_set_backbuffer(runtime->backbuffer());
                    esp_input::begin();
                    touhou::input::TouchController touch;
                    touch.enabled = true;
                    touch.fire = true;
                    touch.sensitivity = 1.0f;

                    ESP_LOGI(TAG, "进入游戏循环");
                    int64_t deadline = esp_timer_get_time();
                    int64_t last_update = deadline;
                    u32 loop_count = 0;
                    while (!g_stop.load(std::memory_order_acquire)) {
                        ++loop_count;
#if CONFIG_TH08_AUTOSTART
                        const int64_t phase_started = esp_timer_get_time();
                        if (loop_count <= 4) {
                            std::printf("TH08_PHASE loop=%u begin\n", unsigned(loop_count));
                        }
#endif
                        touhou::input::TouchState state;
                        esp_input::poll(*runtime, touch, state);
#if CONFIG_TH08_AUTOSTART
                        if (loop_count >= 5 && loop_count <= 17 && (loop_count - 5) % 4 == 0) {
                            std::printf("TH08_AUTO inject select\n");
                            runtime->keyboard_state()[90] = 128;
                        }
#endif
                        const int64_t update_started = esp_timer_get_time();
                        u32 updates = u32((update_started - last_update + 8333) / 16666);
                        last_update = update_started;
                        if (updates == 0) updates = 1;
                        runtime->app.set_timing_rate(1.0f);
                        if (updates > 30) updates = 30;
                        bool step_ok = true;
                        for (u32 update = 0; update < updates; ++update) {
                            runtime->app.session.practice.input.gui_tick();
                            if (!runtime->step(false)) {
                                char detail[192];
                                std::snprintf(detail, sizeof(detail),
                                              "游戏逻辑停止 stage=%d faults=%x loading=%d active=%d invalid=%d",
                                              runtime->status(3), runtime->status(4), runtime->status(7),
                                              runtime->status(1), runtime->status(2));
                                set_error(detail);
                                step_ok = false;
                                break;
                            }
                            if (g_stop.load(std::memory_order_acquire)) break;
                        }
                        if (!step_ok || g_stop.load(std::memory_order_acquire)) break;
#if CONFIG_TH08_AUTOSTART
                        if (loop_count <= 4) {
                            std::printf("TH08_PHASE loop=%u step_ms=%lld updates=%u\n", unsigned(loop_count),
                                        static_cast<long long>((esp_timer_get_time() - phase_started) / 1000),
                                        unsigned(updates));
                        }
#endif
                        if (!runtime->app.draw(1.0f, false, false)) {
                            set_error("游戏绘制失败");
                            break;
                        }
#if CONFIG_TH08_AUTOSTART
                        if (loop_count <= 4) {
                            std::printf("TH08_PHASE loop=%u draw_ms=%lld\n", unsigned(loop_count),
                                        static_cast<long long>((esp_timer_get_time() - phase_started) / 1000));
                        }
                        if (loop_count > 20 && loop_count % 60 == 0) {
                            const int64_t finished = esp_timer_get_time();
                            std::printf("TH08_LOOP loop=%u updates=%u total_ms=%lld\n",
                                        unsigned(loop_count), unsigned(updates),
                                        static_cast<long long>((finished - phase_started) / 1000));
                        }
#endif
                        const int64_t now = esp_timer_get_time();
                        if (now < deadline) {
                            const int64_t wait_ms = (deadline - now) / 1000;
                            if (wait_ms > 0) {
                                vTaskDelay(pdMS_TO_TICKS(wait_ms));
                            }
                        }
                        deadline += 16666;
                        if (esp_timer_get_time() - deadline > 50000) {
                            deadline = esp_timer_get_time();
                        }
                    }
                    ESP_LOGI(TAG, "退出游戏循环");
                    ok = true;
                    runtime->app.shutdown();
                }
            }
        }
        runtime.reset();
        esp_alloc_arena_release();
    }

    esp_display_end();
    display_release_raw_cb();
    // Existing LVGL labels referenced the released font objects. Restore the
    // fonts and rebuild the root while LVGL is still suspended, so no refresh
    // can dereference a stale font before the new screen is installed.
    ui_font_restore_novel();
    if (lvgl_port_lock(1000)) {
        ui_init();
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
    g_active.store(false, std::memory_order_release);
    return ok;
}
