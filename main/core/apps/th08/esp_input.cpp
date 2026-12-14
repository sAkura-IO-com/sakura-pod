#include "esp_input.hpp"

#include <algorithm>
#include <cstring>

#include "esp_lcd_touch.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "core/hardware/touch.h"

#include "BrowserRuntime.hpp"

namespace th08 {
namespace esp_input {
namespace {
using touhou::input::TouchState;
constexpr const char* TAG = "th08_input";
constexpr float kGameY0 = 57.0f;
constexpr float kGameH = 345.0f;
constexpr float kScreenW = 460.0f;

bool s_down = false;
int s_id = 0;
float s_last_x = 0;
float s_last_y = 0;
bool s_focus = false;
u32 s_bomb_serial = 0;
u32 s_escape_serial = 0;
bool s_pause_latched = false;

TouchState make_state(BrowserRuntime& runtime) {
    touhou::input::TouchState s;
    if (!runtime.app.in_game()) {
        return s;
    }
    const auto& a = runtime.app;
    const auto& g = a.game();
    const auto& p = g.player_state;
    if (a.supervisor.state.active == i32(th08::Scene::Ending)) {
        s.context = 2;
        return s;
    }
    if (a.in_game() && (g.globals.game_flags & 8)) {
        s.context = 3;
        return s;
    }
    if (!a.in_game() || a.loading_game() || !g.ready() || g.paused ||
        g.menus.context.pause_state || p.context.game_over ||
        (g.globals.game_flags & 0x60)) {
        return s;
    }
    s.context = g.dialogue.present() ? 2 : 1;
    s.choice = g.dialogue.choosing();
    s.ready = p.life.state != 1 && p.life.state != 2;
    s.instance = g.globals.stage + 1;
    s.x = p.motion.movement.position.x;
    s.y = p.motion.movement.position.y;
    s.fast = g.shots[0].settings().normal_speed * g.player.timing.rate;
    s.slow = g.shots[1].settings().focus_speed * g.player.timing.rate;
    s.min_x = p.input.minimum.x;
    s.min_y = p.input.minimum.y;
    s.max_x = s.min_x + p.input.extent.x;
    s.max_y = s.min_y + p.input.extent.y;
    return s;
}

void map_point(float x, float y, float& nx, float& ny) {
    nx = std::clamp(x / kScreenW, 0.0f, 1.0f);
    ny = std::clamp((y - kGameY0) / kGameH, 0.0f, 1.0f);
}

bool handle_bar(float x, float y) {
    if (y < kGameY0 + kGameH) {
        return false;
    }
    if (x < 153.0f) {
        s_bomb_serial++;
        return true;
    }
    if (x < 306.0f) {
        s_focus = true;
        return true;
    }
    s_escape_serial++;
    return true;
}
}  // namespace

void begin() {
    s_down = false;
    s_id = 0;
    s_focus = false;
    s_pause_latched = false;
    ESP_LOGI(TAG, "触摸输入就绪: %s",
             touch_get_handle() != nullptr ? "yes" : "pending");
}

void poll(BrowserRuntime& runtime, touhou::input::TouchController& touch,
          touhou::input::TouchState& state) {
    state = make_state(runtime);
    const u32 now = u32(esp_timer_get_time() / 1000);

    bool touched = false;
    float x = s_last_x;
    float y = s_last_y;
    auto* handle = touch_get_handle();
    if (handle != nullptr) {
        esp_lcd_touch_read_data(handle);
        esp_lcd_touch_point_data_t point{};
        uint8_t count = 0;
        if (esp_lcd_touch_get_data(handle, &point, &count, 1) == ESP_OK &&
            count > 0) {
            touched = true;
            x = float(point.x);
            y = float(point.y);
            if (!s_down) {
                s_down = true;
                s_id = int(count);
                s_focus = false;
                if (handle_bar(x, y)) {
                    s_last_x = x;
                    s_last_y = y;
                    return;
                }
                float nx = 0;
                float ny = 0;
                map_point(x, y, nx, ny);
                touch.pointer(0, s_id, nx, ny, now, state, s_focus);
            } else if (!handle_bar(x, y)) {
                float nx = 0;
                float ny = 0;
                map_point(x, y, nx, ny);
                touch.pointer(1, s_id, nx, ny, now, state, s_focus);
            }
            s_last_x = x;
            s_last_y = y;
        }
    }
    if (!touched && s_down) {
        s_down = false;
        float nx = 0;
        float ny = 0;
        map_point(s_last_x, s_last_y, nx, ny);
        touch.pointer(2, s_id, nx, ny, now, state, s_focus);
        s_focus = false;
    }

    touch.controls(true, s_focus, s_bomb_serial, s_escape_serial, 0, 0);
    const auto sample = touch.sample(state, now, s_focus, false);
    auto* keys = runtime.keyboard_state();
    std::memset(keys, 0, 256);
    for (int i = 0; i < 256; ++i) {
        if (sample.keys[i]) {
            keys[i] = 128;
        }
    }
    runtime.motion.target(sample.motion, sample.x, sample.y);
}

void set_pause() { s_escape_serial++; }
void set_bomb() { s_bomb_serial++; }
void set_focus(bool pressed) { s_focus = pressed; }
bool focus_pressed() { return s_focus; }
bool pause_pressed() {
    (void)s_pause_latched;
    return false;
}
}  // namespace esp_input
}  // namespace th08
