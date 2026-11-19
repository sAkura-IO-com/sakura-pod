/**
 * @file page_control_center.c
 * @brief 控制中心
 *
 * 布局（428 宽内容区）：
 *   状态行 44
 *   3×2 瓷砖 130×100（WiFi/蓝牙/勿扰/省电/设置/关于）
 *   亮度滑杆 72
 *   音量滑杆 72
 * 总高 44 + 30(gap) + 210 + 72 + 72 + 32(padding) = 460，v1 不做内部滚动，
 * 避免抢壳的纵向手势。
 */
#include "core/ui/pages/page_control_center.h"

#include "core/api/pod_audio.h"
#include "core/api/pod_fs.h"
#include "core/api/pod_power.h"
#include "core/hardware/display.h"
#include "core/net/net_infra.h"
#include "core/ui/ui_app.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_gesture.h"
#include "core/ui/ui_status_bar.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"

#include <stdbool.h>
#include <stdint.h>

#include "esp_log.h"

static const char *TAG = "page_cc";

static bool s_built = false;
static lv_timer_t *s_bright_timer = NULL;
static int32_t s_bright_pending = 0;
static lv_obj_t *s_wifi_tile = NULL;
static lv_obj_t *s_bt_tile = NULL;
static lv_obj_t *s_info_label = NULL;

/* ------------------------------------------------------------------ */
/* 亮度：拖动时 120ms 防抖，定时器在 LVGL 任务内跑（已持锁）            */
/* ------------------------------------------------------------------ */

static void bright_apply_cb(lv_timer_t *timer)
{
    (void)timer;
    display_set_brightness((uint8_t)s_bright_pending);
    lv_timer_pause(s_bright_timer);
}

static void bright_cb(lv_event_t *e)
{
    s_bright_pending = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    lv_timer_reset(s_bright_timer);
    lv_timer_resume(s_bright_timer);
}

static void volume_cb(lv_event_t *e)
{
    const int32_t v = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    pod_audio_set_volume((uint8_t)v);
    ui_status_bar_flash_volume((uint8_t)v);
}

static void info_tick_cb(lv_timer_t *t)
{
    (void)t;
    if (s_info_label == NULL) {
        return;
    }
    pod_battery_t bat;
    char buf[64];
    const bool bat_ok = pod_power_battery(&bat) && bat.percent != 0xFF;
    if (bat_ok) {
        snprintf(buf, sizeof(buf), "%u%%%s  TF:%s", (unsigned)bat.percent,
                 bat.charging ? " " LV_SYMBOL_CHARGE : "",
                 pod_fs_ready() ? "就绪" : "无卡");
    } else {
        snprintf(buf, sizeof(buf), "电量 --%%  TF:%s",
                 pod_fs_ready() ? "就绪" : "无卡");
    }
    lv_label_set_text(s_info_label, buf);
}

/* ------------------------------------------------------------------ */
/* 瓷砖                                                                */
/* ------------------------------------------------------------------ */

static bool tile_on(lv_obj_t *tile)
{
    return (bool)(uintptr_t)lv_obj_get_user_data(tile);
}

static void tile_set_on(lv_obj_t *tile, bool on)
{
    lv_obj_set_user_data(tile, (void *)(uintptr_t)on);
    lv_obj_set_style_bg_color(
        tile, lv_color_hex(on ? UI_COLOR_ACCENT : UI_COLOR_SURFACE), 0);
}

static lv_obj_t *tile_make(lv_obj_t *parent, const char *icon, const char *text,
                           bool on, lv_event_cb_t cb,
                           const ui_app_entry_t *app)
{
    lv_obj_t *tile = ui_tile(parent, 130, 100, cb);
    lv_obj_set_flex_flow(tile, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(tile, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(tile, 6, 0);
    ui_label(tile, icon, ui_font_body(), UI_COLOR_TEXT);
    ui_label(tile, text, ui_font_caption(), UI_COLOR_TEXT_2);
    tile_set_on(tile, on);
    if (app != NULL) {
        lv_obj_set_user_data(tile, (void *)app);
    }
    return tile;
}

static void toggle_cb(lv_event_t *e)
{
    if (ui_gesture_did_drag()) return;
    lv_obj_t *tile = (lv_obj_t *)lv_event_get_target(e);
    tile_set_on(tile, !tile_on(tile));
}

static void wifi_toggle_cb(lv_event_t *e)
{
    if (ui_gesture_did_drag()) return;
    lv_obj_t *tile = (lv_obj_t *)lv_event_get_target(e);
    const bool on = !tile_on(tile);
    tile_set_on(tile, on);
    if (on && s_bt_tile != NULL) {
        tile_set_on(s_bt_tile, false);   /* 硬件互斥：WiFi/蓝牙只能开一个 */
    }
    net_infra_wifi_set(on);
}

static void bt_toggle_cb(lv_event_t *e)
{
    if (ui_gesture_did_drag()) return;
    lv_obj_t *tile = (lv_obj_t *)lv_event_get_target(e);
    const bool on = !tile_on(tile);
    tile_set_on(tile, on);
    if (on && s_wifi_tile != NULL) {
        tile_set_on(s_wifi_tile, false);
    }
    net_infra_bt_set(on);
}

static void app_tile_cb(lv_event_t *e)
{
    if (ui_gesture_did_drag()) return;
    const ui_app_entry_t *app =
        lv_obj_get_user_data((lv_obj_t *)lv_event_get_target(e));
    if (app != NULL) {
        ui_app_open(app);
    }
}

static lv_obj_t *clear_container(lv_obj_t *parent, int32_t w, int32_t h)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    return obj;
}

void page_control_center_ensure(lv_obj_t *page)
{
    if (s_built) {
        return;
    }
    s_built = true;

    lv_obj_t *root = lv_obj_create(page);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(root, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_pos(root, 0, 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_radius(root, 0, 0);
    lv_obj_set_style_pad_left(root, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(root, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_top(root, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_bottom(root, UI_PAGE_PAD_X, 0);
    lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(root, 10, 0);

    /* 状态行 */
    lv_obj_t *status = clear_container(root, 428, 44);
    lv_obj_set_flex_flow(status, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(status, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    ui_label(status, "控制中心", ui_font_title(), UI_COLOR_TEXT);
    s_info_label = ui_label(status, "电量 --%  TF:--", ui_font_caption(),
                            UI_COLOR_TEXT_2);
    lv_timer_create(info_tick_cb, 5000, NULL);
    info_tick_cb(NULL);

    /* 3×2 瓷砖 */
    lv_obj_t *grid = clear_container(root, 428, 210);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(grid, 10, 0);
    lv_obj_set_style_pad_row(grid, 10, 0);

    s_wifi_tile = tile_make(grid, LV_SYMBOL_WIFI, "WiFi", false, wifi_toggle_cb, NULL);
    s_bt_tile = tile_make(grid, LV_SYMBOL_BLUETOOTH, "蓝牙", false, bt_toggle_cb, NULL);
    tile_make(grid, LV_SYMBOL_MUTE, "勿扰", false, toggle_cb, NULL);
    tile_make(grid, LV_SYMBOL_POWER, "省电", false, toggle_cb, NULL);
    tile_make(grid, LV_SYMBOL_SETTINGS, "设置", false, app_tile_cb,
              ui_app_find("settings"));
    tile_make(grid, LV_SYMBOL_LIST, "关于", false, app_tile_cb,
              ui_app_find("about"));

    /* 亮度 */
    ui_slider(root, 428, 0, 255, display_get_brightness(), bright_cb);
    if (s_bright_timer == NULL) {
        s_bright_pending = display_get_brightness();
        s_bright_timer = lv_timer_create(bright_apply_cb, 120, NULL);
        lv_timer_pause(s_bright_timer);
    }

    /* 音量：0~30 档，0 静音 */
    ui_slider(root, 428, POD_AUDIO_VOLUME_MIN, POD_AUDIO_VOLUME_MAX,
              pod_audio_volume(), volume_cb);

    ESP_LOGI(TAG, "control center built");
}
