/**
 * @file app_bt.c
 * @brief 蓝牙：总开关 / 已配对 / 附近设备（整页滚动，条目 100 高）/ 设置 / 详情
 */
#include "core/ui/apps/app_bt.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "core/api/pod.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_gesture.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_input.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_toast.h"
#include "core/ui/ui_widget.h"

#include "esp_log.h"

static const char *TAG = "app_bt";

typedef struct {
    uint8_t bda[6];
    char name[64];
    int8_t rssi;
    bool bonded;
} bt_arg_t;

static lv_obj_t *s_scroll;
static lv_obj_t *s_toggle_row;
static lv_obj_t *s_toggle_sw;
static lv_obj_t *s_bond_box;
static lv_obj_t *s_nearby_box;
static lv_timer_t *s_tick;
static int64_t s_bond_seen = -1;
static int64_t s_scan_seen = -1;
static bool s_auto_started;
static bool s_scan_requested;
static bool s_last_on;
static bool s_last_connected;
static bool s_last_connecting;
static uint32_t s_last_generation;
static pod_bt_scan_pause_t s_last_scan_paused;
static lv_obj_t *s_nearby_title;
static bt_arg_t *s_detail;
static lv_timer_t *s_detail_tick;
static lv_obj_t *s_detail_bond;
static lv_obj_t *s_detail_audio;
static lv_obj_t *s_detail_error;
static lv_obj_t *s_detail_connect;
static lv_obj_t *s_detail_connect_text;
static lv_obj_t *s_detail_forget;

static bool command_ok(esp_err_t err, const char *accepted)
{
    if (err != ESP_OK) {
        ui_toast_show(err == ESP_ERR_NO_MEM ? "操作繁忙，请重试" : "蓝牙操作失败");
        return false;
    }
    if (accepted) ui_toast_show(accepted);
    return true;
}

static void bda_str(const uint8_t bda[6], char *buf, size_t len)
{
    snprintf(buf, len, "%02X:%02X:%02X:%02X:%02X:%02X", bda[0], bda[1], bda[2],
             bda[3], bda[4], bda[5]);
}

/* ------------------------------------------------------------------ */
/* 详情页                                                              */
/* ------------------------------------------------------------------ */

static void detail_connect_cb(lv_event_t *e)
{
    const bt_arg_t *device = lv_obj_get_user_data(lv_event_get_target(e));
    if (!device) return;
    pod_bt_status_t status;
    pod_bt_get_status(&status);
    bool current = memcmp(status.peer_bda, device->bda, 6) == 0;
    if (current && (status.connected || status.connecting)) {
        command_ok(pod_bt_disconnect(), "正在断开蓝牙…");
    } else {
        command_ok(pod_bt_connect(device->bda), "正在连接蓝牙…");
    }
}

static void detail_forget_cb(lv_event_t *e)
{
    const bt_arg_t *device = lv_obj_get_user_data(lv_event_get_target(e));
    if (device) command_ok(pod_bt_forget(device->bda), "正在删除配对…");
}

static void detail_tick_cb(lv_timer_t *timer)
{
    (void)timer;
    if (!s_detail) return;
    pod_bt_status_t status;
    pod_bt_get_status(&status);
    bool current = memcmp(status.peer_bda, s_detail->bda, 6) == 0;
    bool connected = current && status.connected;
    bool connecting = current && status.connecting;
    bool bonded = false;
    for (int i = 0, count = pod_bt_bond_count(); i < count; ++i) {
        pod_bt_device_t device;
        if (pod_bt_bond_get(i, &device) && memcmp(device.bda, s_detail->bda, 6) == 0) {
            bonded = true;
            break;
        }
    }
    ui_config_row_set_value(s_detail_bond, bonded ? "已配对" : "未配对");
    pod_audio_system_status_t audio;
    pod_audio_system_status(&audio);
    const char *state = !status.on ? "蓝牙已关闭" : connecting ? "连接中" :
                        connected ? (status.configured ? "已连接" : "音频准备中") : "未连接";
    if (connected && audio.route == AUDIO_ROUTE_BLUETOOTH) state = "当前音频输出";
    ui_config_row_set_value(s_detail_audio, state);
    lv_label_set_text(s_detail_connect_text, connecting ? "取消连接" : connected ? "断开连接" : "连接");
    if (status.active) lv_obj_remove_state(s_detail_connect, LV_STATE_DISABLED);
    else lv_obj_add_state(s_detail_connect, LV_STATE_DISABLED);
    if (bonded) lv_obj_remove_flag(s_detail_forget, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_detail_forget, LV_OBJ_FLAG_HIDDEN);
    bool failed = current && status.last_error != ESP_OK;
    if (failed) {
        ui_config_row_set_value(s_detail_error, esp_err_to_name(status.last_error));
        lv_obj_remove_flag(s_detail_error, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_detail_error, LV_OBJ_FLAG_HIDDEN);
    }
}

static void detail_exit(ui_page_t *page)
{
    (void)page;
    if (s_detail_tick) lv_timer_delete(s_detail_tick);
    s_detail_tick = NULL;
    s_detail = NULL;
    s_detail_bond = s_detail_audio = s_detail_error = NULL;
    s_detail_connect = s_detail_connect_text = s_detail_forget = NULL;
}

static void detail_destroy(void *arg)
{
    free(arg);
}

static void bt_detail_build(ui_page_t *page, void *arg)
{
    bt_arg_t *ap = (bt_arg_t *)arg;
    lv_obj_t *parent = ui_page_content(page);

    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_set_size(list, UI_SCREEN_W, UI_SCREEN_H - UI_HEADER_H);
    lv_obj_set_pos(list, 0, 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_radius(list, 0, 0);
    lv_obj_set_style_pad_left(list, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(list, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_top(list, 4, 0);
    lv_obj_set_style_pad_bottom(list, 16, 0);
    lv_obj_set_style_pad_row(list, UI_ROW_GAP, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(list, lv_color_hex(0x333333),
                              LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(list, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(list, 4, LV_PART_SCROLLBAR);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);

    char mac[24];
    static const uint8_t zero[6] = { 0 };
    bda_str(ap != NULL ? ap->bda : zero, mac, sizeof(mac));
    ui_config_row(list, "设备名称", ap != NULL ? ap->name : "--", NULL);
    ui_config_row(list, "MAC 地址", mac, NULL);
    if (ap != NULL && ap->rssi != -128) {
        char rssi[24];
        snprintf(rssi, sizeof(rssi), "%d dBm", (int)ap->rssi);
        ui_config_row(list, "信号强度", rssi, NULL);
    }
    s_detail = ap;
    s_detail_bond = ui_config_row(list, "配对状态", "--", NULL);
    s_detail_audio = ui_config_row(list, "音频连接", "--", NULL);
    s_detail_error = ui_config_row(list, "连接错误", "", NULL);
    lv_obj_add_flag(s_detail_error, LV_OBJ_FLAG_HIDDEN);
    s_detail_connect = ui_menu_row(list, LV_SYMBOL_BLUETOOTH, 0x3B82F6,
                                   0x3B82F6, "连接", detail_connect_cb);
    s_detail_connect_text = lv_obj_get_child(s_detail_connect, 1);
    lv_obj_set_user_data(s_detail_connect, ap);
    s_detail_forget = ui_menu_row(list, LV_SYMBOL_TRASH, 0xEF4444,
                                  0xEF4444, "删除配对", detail_forget_cb);
    lv_obj_set_user_data(s_detail_forget, ap);
    s_detail_tick = lv_timer_create(detail_tick_cb, 500, NULL);
    detail_tick_cb(NULL);
}

static const ui_page_desc_t k_bt_detail_page = {
    .id = "bt_detail",
    .title = "设备详情",
    .build = bt_detail_build,
    .on_exit = detail_exit,
    .on_destroy = detail_destroy,
};

/* ------------------------------------------------------------------ */
/* 蓝牙设置                                                            */
/* ------------------------------------------------------------------ */

static lv_obj_t *s_name_row;
static lv_obj_t *s_disc_row;
static lv_obj_t *s_disc_sw;
static lv_timer_t *s_cfg_tick;

static void cfg_tick_cb(lv_timer_t *t)
{
    (void)t;
    pod_bt_status_t st;
    pod_bt_get_status(&st);
    if (s_name_row != NULL) {
        ui_config_row_set_value(s_name_row, st.name[0] ? st.name : "--");
    }
    if (s_disc_row != NULL) {
        ui_config_row_set_value(s_disc_row, st.discoverable ? "开" : "关");
        ui_toggle_row_set(s_disc_sw, st.discoverable);
    }
}

static void name_done(const char *text, bool accepted, void *ctx)
{
    (void)ctx;
    if (!accepted || text[0] == '\0') return;
    if (!command_ok(pod_bt_set_name(text), NULL)) return;
    if (s_name_row != NULL) ui_config_row_set_value(s_name_row, text);
}

static void name_row_cb(lv_event_t *e)
{
    (void)e;
    pod_bt_status_t st;
    pod_bt_get_status(&st);
    ui_input_open("蓝牙名称", st.name, 31, false, name_done, NULL);
}

static void disc_row_cb(lv_event_t *e)
{
    (void)e;
    pod_bt_status_t st;
    pod_bt_get_status(&st);
    const bool on = !st.discoverable;
    if (!command_ok(pod_bt_set_discoverable(on), NULL)) return;
    ui_toggle_row_set(s_disc_sw, on);
    if (s_disc_row != NULL) ui_config_row_set_value(s_disc_row, on ? "开" : "关");
}

static void bt_settings_build(ui_page_t *page, void *arg)
{
    (void)arg;
    lv_obj_t *parent = ui_page_content(page);

    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_set_size(list, UI_SCREEN_W, UI_SCREEN_H - UI_HEADER_H);
    lv_obj_set_pos(list, 0, 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_radius(list, 0, 0);
    lv_obj_set_style_pad_left(list, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(list, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_top(list, 4, 0);
    lv_obj_set_style_pad_row(list, UI_ROW_GAP, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);

    pod_bt_status_t st;
    pod_bt_get_status(&st);
    s_name_row = ui_config_row(list, "本机名称",
                               st.name[0] ? st.name : "--", name_row_cb);
    s_disc_row = ui_toggle_row(list, "可被发现",
                               st.discoverable ? "开" : "关",
                               st.discoverable, disc_row_cb, &s_disc_sw);
    ui_config_row(list, "本机 MAC", st.mac[0] ? st.mac : "--", NULL);

    if (s_cfg_tick != NULL) lv_timer_delete(s_cfg_tick);
    s_cfg_tick = lv_timer_create(cfg_tick_cb, 1000, NULL);
    cfg_tick_cb(NULL);
}

static void bt_settings_exit(ui_page_t *page)
{
    (void)page;
    if (s_cfg_tick != NULL) {
        lv_timer_delete(s_cfg_tick);
        s_cfg_tick = NULL;
    }
    s_name_row = NULL;
    s_disc_row = NULL;
    s_disc_sw = NULL;
}

static const ui_page_desc_t k_bt_settings_page = {
    .id = "bt_settings",
    .title = "蓝牙设置",
    .build = bt_settings_build,
    .on_exit = bt_settings_exit,
};

/* ------------------------------------------------------------------ */
/* 主页面                                                              */
/* ------------------------------------------------------------------ */

static void device_row_cb(lv_event_t *e)
{
    const bt_arg_t *device = lv_obj_get_user_data(lv_event_get_target(e));
    if (!device) return;
    bt_arg_t *arg = malloc(sizeof(*arg));
    if (!arg) return;
    *arg = *device;
    if (!ui_page_open(&k_bt_detail_page, arg)) free(arg);
}

static void device_row_delete_cb(lv_event_t *e)
{
    free(lv_obj_get_user_data(lv_event_get_target(e)));
}

static void device_row(lv_obj_t *parent, const pod_bt_device_t *device, const char *subtitle)
{
    bt_arg_t *arg = calloc(1, sizeof(*arg));
    if (!arg) return;
    memcpy(arg->bda, device->bda, sizeof(arg->bda));
    snprintf(arg->name, sizeof(arg->name), "%s", device->name);
    arg->rssi = device->rssi;
    arg->bonded = device->bonded;
    lv_obj_t *row = ui_list_row(parent, arg->name, subtitle, device_row_cb);
    lv_obj_set_style_text_font(lv_obj_get_child(row, 0), ui_font_row_title(), 0);
    lv_obj_set_user_data(row, arg);
    lv_obj_add_event_cb(row, device_row_delete_cb, LV_EVENT_DELETE, NULL);
}

static void settings_row_cb(lv_event_t *e)
{
    (void)e;
    ui_page_open(&k_bt_settings_page, NULL);
}

static int device_snapshot(bool bonds, pod_bt_device_t **devices, pod_bt_status_t *status)
{
    pod_bt_get_status(status);
    int count = status->on ? (bonds ? pod_bt_bond_count() : pod_bt_scan_count()) : 0;
    *devices = count ? malloc((size_t)count * sizeof(**devices)) : NULL;
    if (count && !*devices) return -1;
    for (int i = 0; i < count; ++i) {
        bool found = bonds ? pod_bt_bond_get(i, &(*devices)[i]) : pod_bt_scan_get(i, &(*devices)[i]);
        if (!found) goto retry;
    }
    pod_bt_status_t after;
    pod_bt_get_status(&after);
    if (status->on != after.on || (bonds ? status->bond_revision != after.bond_revision :
                                         status->scan_revision != after.scan_revision)) goto retry;
    return count;
retry:
    free(*devices);
    *devices = NULL;
    return -1;
}

static void bond_rebuild(void)
{
    if (!s_bond_box) return;
    pod_bt_status_t status;
    pod_bt_device_t *devices;
    int count = device_snapshot(true, &devices, &status);
    if (count < 0) return;
    int32_t y = s_scroll ? lv_obj_get_scroll_y(s_scroll) : 0;
    lv_obj_clean(s_bond_box);
    for (int i = 0; i < count; ++i) {
        char mac[24];
        bda_str(devices[i].bda, mac, sizeof(mac));
        bool current = memcmp(devices[i].bda, status.peer_bda, 6) == 0;
        const char *subtitle = current && status.connected ? "已连接" :
                               current && status.connecting ? "连接中" : mac;
        device_row(s_bond_box, &devices[i], subtitle);
    }
    if (!count) ui_section_label(s_bond_box, status.on ? "暂无已配对设备" : "蓝牙已关闭");
    free(devices);
    s_bond_seen = status.bond_revision;
    if (s_scroll) lv_obj_scroll_to_y(s_scroll, y, LV_ANIM_OFF);
}

static void nearby_rebuild(void)
{
    if (!s_nearby_box) return;
    pod_bt_status_t status;
    pod_bt_device_t *devices;
    int count = device_snapshot(false, &devices, &status);
    if (count < 0) return;
    int32_t y = s_scroll ? lv_obj_get_scroll_y(s_scroll) : 0;
    lv_obj_clean(s_nearby_box);
    for (int i = 0; i < count; ++i) {
        char rssi[24];
        snprintf(rssi, sizeof(rssi), "%d dBm", (int)devices[i].rssi);
        bool current = memcmp(devices[i].bda, status.peer_bda, 6) == 0;
        const char *subtitle = current && status.connected ? "已连接" :
                               current && status.connecting ? "连接中" : rssi;
        device_row(s_nearby_box, &devices[i], subtitle);
    }
    if (!count) {
        const char *text = !status.on ? "蓝牙已关闭 · 请开启" :
                           status.scan_paused == POD_BT_SCAN_PAUSED_STREAMING ? "音频播放期间暂停扫描" :
                           status.connecting ? "正在连接设备…" : "等待扫描结果…";
        ui_section_label(s_nearby_box, text);
    }
    free(devices);
    s_scan_seen = status.scan_revision;
    if (s_scroll) lv_obj_scroll_to_y(s_scroll, y, LV_ANIM_OFF);
}

static void toggle_cb(lv_event_t *e)
{
    (void)e;
    pod_bt_status_t status;
    pod_bt_get_status(&status);
    bool on = !status.on;
    s_auto_started = true;
    if (!command_ok(pod_bt_set(on), on ? "正在开启蓝牙…" : "正在关闭蓝牙…")) return;
    ui_toggle_row_set(s_toggle_sw, on);
    s_scan_requested = false;
    s_bond_seen = s_scan_seen = -1;
}

static void tick_cb(lv_timer_t *timer)
{
    (void)timer;
    pod_bt_status_t status;
    pod_bt_get_status(&status);
    if (s_toggle_row) {
        const char *value = !status.on ? "关闭" : status.connected ? "已连接" :
                            status.connecting ? "连接中" : status.active ? "开启" :
                            status.last_error != ESP_OK ? "启动失败" : "启动中";
        ui_config_row_set_value(s_toggle_row, value);
        ui_toggle_row_set(s_toggle_sw, status.on);
    }
    if (pod_bt_auto_enable_on_page() && !status.on && !s_auto_started) {
        s_auto_started = true;
        command_ok(pod_bt_set(true), NULL);
    }
    if (status.on != s_last_on || status.connected != s_last_connected ||
        status.connecting != s_last_connecting || status.generation != s_last_generation) {
        s_bond_seen = s_scan_seen = -1;
        s_last_on = status.on;
        s_last_connected = status.connected;
        s_last_connecting = status.connecting;
        s_last_generation = status.generation;
    }
    if (status.scan_paused != s_last_scan_paused) {
        s_scan_seen = -1;
        s_last_scan_paused = status.scan_paused;
    }
    if (s_nearby_title) {
        const char *title = status.scanning ? "附近的蓝牙 · 扫描中" :
                            status.on && status.scan_paused != POD_BT_SCAN_NOT_PAUSED ?
                            "附近的蓝牙 · 扫描已暂停" : "附近的蓝牙";
        lv_label_set_text(s_nearby_title, title);
    }
    if (s_bond_seen != status.bond_revision) bond_rebuild();
    if (s_scan_seen != status.scan_revision) nearby_rebuild();
    if (!status.on) s_scan_requested = false;
    if (status.on && status.active && !s_scan_requested) {
        s_scan_requested = pod_bt_scan_start() == ESP_OK;
    }
}

static void bt_build(ui_page_t *page, void *arg)
{
    (void)arg;
    lv_obj_t *parent = ui_page_content(page);

    s_scroll = lv_obj_create(parent);
    lv_obj_set_size(s_scroll, UI_SCREEN_W, UI_SCREEN_H - UI_HEADER_H);
    lv_obj_set_pos(s_scroll, 0, 0);
    lv_obj_set_style_bg_opa(s_scroll, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_scroll, 0, 0);
    lv_obj_set_style_radius(s_scroll, 0, 0);
    lv_obj_set_style_pad_left(s_scroll, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(s_scroll, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_top(s_scroll, 2, 0);
    lv_obj_set_style_pad_bottom(s_scroll, 16, 0);
    lv_obj_set_style_pad_row(s_scroll, UI_ROW_GAP, 0);
    lv_obj_set_scroll_dir(s_scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_scroll, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(s_scroll, lv_color_hex(0x333333),
                              LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(s_scroll, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(s_scroll, 4, LV_PART_SCROLLBAR);
    lv_obj_set_flex_flow(s_scroll, LV_FLEX_FLOW_COLUMN);

    s_toggle_row = ui_toggle_row(s_scroll, "蓝牙", "关闭", false, toggle_cb,
                                 &s_toggle_sw);

    ui_section_label(s_scroll, "已配对设备");
    s_bond_box = lv_obj_create(s_scroll);
    lv_obj_remove_flag(s_bond_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_width(s_bond_box, LV_PCT(100));
    lv_obj_set_height(s_bond_box, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(s_bond_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_bond_box, 0, 0);
    lv_obj_set_style_radius(s_bond_box, 0, 0);
    lv_obj_set_style_pad_all(s_bond_box, 0, 0);
    lv_obj_set_style_pad_row(s_bond_box, UI_ROW_GAP, 0);
    lv_obj_set_flex_flow(s_bond_box, LV_FLEX_FLOW_COLUMN);

    s_nearby_title = ui_section_label(s_scroll, "附近的蓝牙");
    s_nearby_box = lv_obj_create(s_scroll);
    lv_obj_remove_flag(s_nearby_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_width(s_nearby_box, LV_PCT(100));
    lv_obj_set_height(s_nearby_box, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(s_nearby_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_nearby_box, 0, 0);
    lv_obj_set_style_radius(s_nearby_box, 0, 0);
    lv_obj_set_style_pad_all(s_nearby_box, 0, 0);
    lv_obj_set_style_pad_row(s_nearby_box, UI_ROW_GAP, 0);
    lv_obj_set_flex_flow(s_nearby_box, LV_FLEX_FLOW_COLUMN);

    ui_menu_row(s_scroll, LV_SYMBOL_SETTINGS, 0x64748B, 0x334155, "蓝牙设置",
                settings_row_cb);

    s_bond_seen = -1;
    s_scan_seen = -1;
    s_auto_started = false;
    s_scan_requested = false;
    s_last_on = s_last_connected = s_last_connecting = false;
    s_last_generation = 0;
    bond_rebuild();
    nearby_rebuild();

    if (s_tick != NULL) lv_timer_delete(s_tick);
    s_tick = lv_timer_create(tick_cb, 500, NULL);
    tick_cb(NULL);
    ESP_LOGI(TAG, "bt page built");
}

static void bt_exit(ui_page_t *page)
{
    (void)page;
    pod_bt_scan_stop();
    if (s_tick != NULL) {
        lv_timer_delete(s_tick);
        s_tick = NULL;
    }
    s_scroll = NULL;
    s_toggle_row = NULL;
    s_toggle_sw = NULL;
    s_bond_box = NULL;
    s_nearby_box = NULL;
    s_nearby_title = NULL;
    s_scan_requested = false;
    s_bond_seen = -1;
    s_scan_seen = -1;
    s_auto_started = false;
}

const ui_page_desc_t app_bt_page_desc = {
    .id = "bluetooth",
    .title = "蓝牙",
    .build = bt_build,
    .on_exit = bt_exit,
};
