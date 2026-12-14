#pragma once

#include "../upstream/portable/input/TouchController.hpp"

namespace th08 {
class BrowserRuntime;
namespace esp_input {
void begin();
void poll(BrowserRuntime& runtime, touhou::input::TouchController& touch,
          touhou::input::TouchState& state);
void set_pause();
void set_bomb();
void set_focus(bool pressed);
bool focus_pressed();
bool pause_pressed();
}  // namespace esp_input
}  // namespace th08
