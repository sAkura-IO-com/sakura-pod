/**
 * @file page_control_center.c
 * @brief 控制中心：WiFi/蓝牙真实状态 + 亮度/音量实时值
 */
#include "core/ui/pages/page_control_center.h"

#include "core/api/pod.h"
#include "core/hardware/display.h"
#include "core/storage/config_store.h"
#include "core/net/net_infra.h"
#include "core/ui/ui_app.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_gesture.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_status_bar.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "esp_log.h"

static const char *TAG = "page_cc";

static bool s_built = false;
static lv_timer_t *s_bright_timer = NULL;
static int32_t s_bright_pending = 0;
static lv_timer_t *s_tick = NULL;

static lv_obj_t *s_wifi_tile = NULL;
static lv_obj_t *s_bt_tile = NULL;
static lv_obj_t *s_wifi_text = NULL;
static lv_obj_t *s_bt_text = NULL;
static lv_obj_t *s_info_label = NULL;
static lv_obj_t *s_vol_slider = NULL;
static lv_obj_t *s_bright_slider = NULL;
static bool s_long_fired = false;

/* ------------------------------------------------------------------ */
/* 亮度：拖动时 120ms 防抖                                             */
/* ------------------------------------------------------------------ */

static void bright_apply_cb(lv_timer_t *timer)
{
    (void)timer;
    display_set_brightness((uint8_t)s_bright_pending);
    config_store_set_brightness((uint8_t)s_bright_pending);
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

/* ------------------------------------------------------------------ */
/* 瓷砖                                                                */
/* ------------------------------------------------------------------ */

static bool tile_on(lv_obj_t *tile)
{
    return (bool)(uintptr_t)lv_obj_get_user_data(tile);
}

static void tile_set_on(lv_obj_t *tile, bool on)
{
    if (tile == NULL) {
        return;
    }
    if (tile_on(tile) == on) {
        return;   /* 每秒轮询：状态没变不重设样式，避免隐藏页 churn */
    }
    lv_obj_set_user_data(tile, (void *)(uintptr_t)on);
    lv_obj_set_style_bg_color(
        tile, lv_color_hex(on ? UI_COLOR_ACTIVE : UI_COLOR_SURFACE), 0);
    lv_obj_t *t = lv_obj_get_child(tile, 1);
    if (t != NULL) {
        lv_obj_set_style_text_color(
            t, lv_color_hex(on ? UI_COLOR_TEXT : UI_COLOR_TEXT_2), 0);
    }
}

static lv_obj_t *tile_make(lv_obj_t *parent, const char *icon, const char *text,
                           bool on, lv_event_cb_t cb,
                           const ui_app_entry_t *app, lv_obj_t **out_text)
{
    lv_obj_t *tile = ui_tile(parent, 130, 100, cb);
    lv_obj_set_flex_flow(tile, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(tile, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(tile, 6, 0);
    ui_label(tile, icon, ui_font_body(), UI_COLOR_TEXT);
    lv_obj_t *t = ui_label(tile, text, ui_font_caption(), UI_COLOR_TEXT_2);
    tile_set_on(tile, on);
    if (app != NULL) {
        lv_obj_set_user_data(tile, (void *)app);
    }
    if (out_text != NULL) {
        *out_text = t;
    }
    return tile;
}

static void wifi_toggle_cb(lv_event_t *e)
{
    if (ui_gesture_did_drag()) return;
    if (s_long_fired) { s_long_fired = false; return; }
    lv_obj_t *tile = (lv_obj_t *)lv_event_get_target(e);
    const bool on = !tile_on(tile);
    tile_set_on(tile, on);
    if (on && s_bt_tile != NULL) {
        tile_set_on(s_bt_tile, false);   /* 硬件互斥 */
    }
    net_infra_wifi_set(on);
}

static void bt_toggle_cb(lv_event_t *e)
{
    if (ui_gesture_did_drag()) return;
    if (s_long_fired) { s_long_fired = false; return; }
    lv_obj_t *tile = (lv_obj_t *)lv_event_get_target(e);
    const bool on = !tile_on(tile);
    tile_set_on(tile, on);
    if (on && s_wifi_tile != NULL) {
        tile_set_on(s_wifi_tile, false);
    }
    if (pod_bt_set(on) != ESP_OK) {
        tile_set_on(tile, !on);
        pod_ui_toast("操作繁忙，请重试");
    }
}

static void tile_pressed_cb(lv_event_t *e)
{
    (void)e;
    s_long_fired = false;
}

static void wifi_long_cb(lv_event_t *e)
{
    if (ui_gesture_did_drag()) return;
    (void)e;
    s_long_fired = true;
    pod_ui_open_app("wifi");
}

static void bt_long_cb(lv_event_t *e)
{
    if (ui_gesture_did_drag()) return;
    (void)e;
    s_long_fired = true;
    pod_ui_open_app("bluetooth");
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

/* ------------------------------------------------------------------ */
/* 实时状态刷新                                                        */
/* ------------------------------------------------------------------ */

static bool slider_busy(lv_obj_t *slider)
{
    return slider != NULL && lv_obj_has_state(slider, LV_STATE_PRESSED);
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;
    net_status_t net;
    net_infra_get_status(&net);

    tile_set_on(s_wifi_tile, net.wifi_on);
    if (s_wifi_text != NULL) {
        lv_label_set_text(s_wifi_text,
                          net.wifi_connected ? "已连接"
                                             : (net.wifi_on ? "连接中" : "关闭"));
    }

    pod_bt_status_t bt;
    pod_bt_get_status(&bt);
    tile_set_on(s_bt_tile, bt.on);
    if (s_bt_text != NULL) {
        const char *text = !bt.on ? "关闭" : bt.connected ? "已连接" :
                           bt.connecting ? "连接中" : bt.active ? "开启" :
                           bt.last_error != ESP_OK ? "启动失败" : "启动中";
        lv_label_set_text(s_bt_text, text);
    }

    /* 滑杆：拖动中不覆盖用户输入，其余时间跟随真实硬件/配置值 */
    if (!slider_busy(s_vol_slider)) {
        lv_slider_set_value(s_vol_slider, pod_audio_volume(), LV_ANIM_OFF);
    }
    if (!slider_busy(s_bright_slider)) {
        lv_slider_set_value(s_bright_slider, display_get_brightness(),
                            LV_ANIM_OFF);
    }

    if (s_info_label != NULL) {
        pod_battery_t bat;
        char buf[128];
        const bool bat_ok = pod_power_battery(&bat) && bat.percent != 0xFF;
        if (bat_ok) {
            snprintf(buf, sizeof(buf), "电量 %u%%  TF:%s  WiFi:%s",
                     (unsigned)bat.percent,
                     pod_fs_ready() ? "就绪" : "无卡",
                     net.wifi_connected ? "已连"
                                        : (net.wifi_on ? "连接中" : "关"));
        } else {
            snprintf(buf, sizeof(buf), "电量 --  TF:%s  WiFi:%s",
                     pod_fs_ready() ? "就绪" : "无卡",
                     net.wifi_connected ? "已连"
                                        : (net.wifi_on ? "连接中" : "关"));
        }
        lv_label_set_text(s_info_label, buf);
    }
}

/* ------------------------------------------------------------------ */

void page_control_center_ensure(lv_obj_t *page)
{
    if (s_built) {
        return;
    }
    s_built = true;

    ui_header_create(page, "控制中心");

    lv_obj_t *root = lv_obj_create(page);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(root, UI_SCREEN_W, UI_SCREEN_H - UI_HEADER_H);
    lv_obj_set_pos(root, 0, UI_HEADER_H);
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_radius(root, 0, 0);
    lv_obj_set_style_pad_left(root, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(root, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_top(root, 2, 0);
    lv_obj_set_style_pad_bottom(root, UI_PAGE_PAD_X, 0);
    lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(root, 8, 0);

    s_info_label = ui_label(root, "电量 --", ui_font_caption(),
                            UI_COLOR_TEXT_2);

    lv_obj_t *grid = clear_container(root, UI_SCREEN_W - 2 * UI_PAGE_PAD_X, 100);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(grid, 10, 0);
    lv_obj_set_style_pad_row(grid, 10, 0);

    s_wifi_tile = tile_make(grid, LV_SYMBOL_WIFI, "关闭", false,
                            wifi_toggle_cb, NULL, &s_wifi_text);
    s_bt_tile = tile_make(grid, LV_SYMBOL_BLUETOOTH, "关闭", false,
                          bt_toggle_cb, NULL, &s_bt_text);
    tile_make(grid, LV_SYMBOL_SETTINGS, "设置", false, app_tile_cb,
              ui_app_find("settings"), NULL);

    lv_obj_add_event_cb(s_wifi_tile, tile_pressed_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_wifi_tile, wifi_long_cb, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_add_event_cb(s_bt_tile, tile_pressed_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_bt_tile, bt_long_cb, LV_EVENT_LONG_PRESSED, NULL);

    ui_label(root, "亮度", ui_font_caption(), UI_COLOR_TEXT_2);
    s_bright_slider = ui_slider(root, UI_SCREEN_W - 2 * UI_PAGE_PAD_X, 0, 255,
                                display_get_brightness(), bright_cb);
    if (s_bright_timer == NULL) {
        s_bright_pending = display_get_brightness();
        s_bright_timer = lv_timer_create(bright_apply_cb, 120, NULL);
        lv_timer_pause(s_bright_timer);
    }

    ui_label(root, "音量", ui_font_caption(), UI_COLOR_TEXT_2);
    s_vol_slider = ui_slider(root, UI_SCREEN_W - 2 * UI_PAGE_PAD_X,
                             POD_AUDIO_VOLUME_MIN,
                             POD_AUDIO_VOLUME_MAX, pod_audio_volume(),
                             volume_cb);

    if (s_tick != NULL) {
        lv_timer_delete(s_tick);
    }
    s_tick = lv_timer_create(tick_cb, 1000, NULL);
    tick_cb(NULL);

    ESP_LOGI(TAG, "control center built");
}
