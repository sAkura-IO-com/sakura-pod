/**
 * @file app_bt.c
 * @brief 蓝牙：总开关 / 已配对 / 附近设备（整页滚动，条目 100 高）/ 设置 / 详情
 */
#include "core/ui/apps/app_bt.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "core/net/net_infra.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_gesture.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_input.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_toast.h"
#include "core/ui/ui_widget.h"

#include "esp_log.h"
#include "esp_timer.h"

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
static int s_bond_seen = -1;
static int s_scan_seen = -1;
#if NET_AUTO_ENABLE_ON_PAGE
static bool s_auto_started;
#endif
static int64_t s_last_scan_us;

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
    (void)e;
    ui_toast_show_ms("请在蓝牙设备上选择 SakuraPod 完成配对/连接", 3500);
}

static void detail_forget_cb(lv_event_t *e)
{
    bt_arg_t *ap = (bt_arg_t *)lv_obj_get_user_data(lv_event_get_target(e));
    if (ap == NULL) return;
    net_infra_bt_forget(ap->bda);
    ui_toast_show("已删除配对记录");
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
    bool is_bonded = false;
    const int bn = net_infra_bt_bond_count();
    for (int i = 0; i < bn && ap != NULL; i++) {
        net_bt_device_t d;
        if (net_infra_bt_bond_get(i, &d) && memcmp(d.bda, ap->bda, 6) == 0) {
            is_bonded = true;
            break;
        }
    }
    ui_config_row(list, "配对状态", is_bonded ? "已配对" : "未配对", NULL);
    ui_config_row(list, "音频连接", "需设备端发起（A2DP 待接入）", NULL);

    lv_obj_t *connect = ui_menu_row(list, LV_SYMBOL_BLUETOOTH, 0x3B82F6,
                                    0x8B5CF6, "连接", detail_connect_cb);
    lv_obj_set_user_data(connect, ap);
    if (is_bonded) {
        lv_obj_t *forget = ui_menu_row(list, LV_SYMBOL_TRASH, 0xEF4444,
                                       0xF97316, "删除配对", detail_forget_cb);
        lv_obj_set_user_data(forget, ap);
    }
}

static const ui_page_desc_t k_bt_detail_page = {
    .id = "bt_detail",
    .title = "设备详情",
    .build = bt_detail_build,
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
    net_status_t st;
    net_infra_get_status(&st);
    if (s_name_row != NULL) {
        ui_config_row_set_value(s_name_row, st.bt_name[0] ? st.bt_name : "--");
    }
    if (s_disc_row != NULL) {
        ui_config_row_set_value(s_disc_row, st.bt_discoverable ? "开" : "关");
        ui_toggle_row_set(s_disc_sw, st.bt_discoverable);
    }
}

static void name_done(const char *text, bool accepted, void *ctx)
{
    (void)ctx;
    if (!accepted || text[0] == '\0') return;
    net_infra_bt_set_name(text);
    if (s_name_row != NULL) ui_config_row_set_value(s_name_row, text);
}

static void name_row_cb(lv_event_t *e)
{
    (void)e;
    net_status_t st;
    net_infra_get_status(&st);
    ui_input_open("蓝牙名称", st.bt_name, 31, false, name_done, NULL);
}

static void disc_row_cb(lv_event_t *e)
{
    net_status_t st;
    net_infra_get_status(&st);
    const bool on = !st.bt_discoverable;
    net_infra_bt_set_discoverable(on);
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

    net_status_t st;
    net_infra_get_status(&st);
    s_name_row = ui_config_row(list, "本机名称",
                               st.bt_name[0] ? st.bt_name : "--", name_row_cb);
    s_disc_row = ui_toggle_row(list, "可被发现",
                               st.bt_discoverable ? "开" : "关",
                               st.bt_discoverable, disc_row_cb, &s_disc_sw);
    ui_config_row(list, "本机 MAC", st.bt_mac[0] ? st.bt_mac : "--", NULL);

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

static void open_detail(const net_bt_device_t *d)
{
    bt_arg_t *ap = calloc(1, sizeof(*ap));
    if (ap == NULL) return;
    memcpy(ap->bda, d->bda, 6);
    snprintf(ap->name, sizeof(ap->name), "%s", d->name);
    ap->rssi = d->rssi;
    ap->bonded = d->bonded;
    if (ui_page_open(&k_bt_detail_page, ap) == NULL) free(ap);
}

static void bond_row_cb(lv_event_t *e)
{
    lv_obj_t *row = (lv_obj_t *)lv_event_get_target(e);
    const uint32_t idx = (uint32_t)(uintptr_t)lv_obj_get_user_data(row);
    net_bt_device_t d;
    if (!net_infra_bt_bond_get((int)idx, &d)) return;
    open_detail(&d);
}

static void nearby_row_cb(lv_event_t *e)
{
    lv_obj_t *row = (lv_obj_t *)lv_event_get_target(e);
    const uint32_t idx = (uint32_t)(uintptr_t)lv_obj_get_user_data(row);
    net_bt_device_t d;
    if (!net_infra_bt_scan_get((int)idx, &d)) return;
    open_detail(&d);
}

static void settings_row_cb(lv_event_t *e)
{
    (void)e;
    ui_page_open(&k_bt_settings_page, NULL);
}

static void bond_rebuild(void)
{
    if (s_bond_box == NULL) return;
    const int32_t y = s_scroll ? lv_obj_get_scroll_y(s_scroll) : 0;
    lv_obj_clean(s_bond_box);
    net_status_t st;
    net_infra_get_status(&st);
    if (!st.bt_on) {
        ui_section_label(s_bond_box, "蓝牙已关闭");
        if (s_scroll) lv_obj_scroll_to_y(s_scroll, y, LV_ANIM_OFF);
        return;
    }
    const int n = net_infra_bt_bond_count();
    for (int i = 0; i < n; i++) {
        net_bt_device_t d;
        if (!net_infra_bt_bond_get(i, &d)) continue;
        char mac[24];
        bda_str(d.bda, mac, sizeof(mac));
        lv_obj_t *row = ui_list_row(s_bond_box, d.name, mac, bond_row_cb);
        lv_obj_set_user_data(row, (void *)(uintptr_t)i);
    }
    if (n == 0) {
        ui_section_label(s_bond_box, "暂无已配对设备");
    }
    if (s_scroll) lv_obj_scroll_to_y(s_scroll, y, LV_ANIM_OFF);
}

static void nearby_rebuild(void)
{
    if (s_nearby_box == NULL) return;
    const int32_t y = s_scroll ? lv_obj_get_scroll_y(s_scroll) : 0;
    lv_obj_clean(s_nearby_box);
    net_status_t st;
    net_infra_get_status(&st);
    if (!st.bt_on) {
        ui_section_label(s_nearby_box, "蓝牙已关闭 · 请开启");
        if (s_scroll) lv_obj_scroll_to_y(s_scroll, y, LV_ANIM_OFF);
        return;
    }
    const int n = net_infra_bt_scan_count();
    for (int i = 0; i < n; i++) {
        net_bt_device_t d;
        if (!net_infra_bt_scan_get(i, &d)) continue;
        char rssi[24];
        snprintf(rssi, sizeof(rssi), "%d dBm", (int)d.rssi);
        lv_obj_t *row = ui_list_row(s_nearby_box, d.name, rssi, nearby_row_cb);
        lv_obj_set_user_data(row, (void *)(uintptr_t)i);
    }
    if (n == 0) {
        ui_section_label(s_nearby_box, "正在扫描…");
    }
    if (s_scroll) lv_obj_scroll_to_y(s_scroll, y, LV_ANIM_OFF);
}

static void toggle_cb(lv_event_t *e)
{
    net_status_t st;
    net_infra_get_status(&st);
    const bool on = !st.bt_on;
#if NET_AUTO_ENABLE_ON_PAGE
    s_auto_started = true;
#endif
    net_infra_bt_set(on);
    ui_toggle_row_set(s_toggle_sw, on);
    s_bond_seen = s_scan_seen = -1;
    bond_rebuild();
    nearby_rebuild();
    ui_toast_show(on ? "正在开启蓝牙…" : "蓝牙已关闭");
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;
    net_status_t st;
    net_infra_get_status(&st);

    if (s_toggle_row != NULL) {
        ui_config_row_set_value(s_toggle_row,
                                st.bt_on ? (st.bt_active ? "开启" : "启动中")
                                         : "关闭");
        ui_toggle_row_set(s_toggle_sw, st.bt_on);
    }
    #if NET_AUTO_ENABLE_ON_PAGE
    if (!st.bt_on && !s_auto_started) {
        s_auto_started = true;
        net_infra_bt_set(true);
    }
#endif
    if (!st.bt_on) {
        s_bond_seen = s_scan_seen = -1;
        return;
    }
    if (!st.bt_active) return;

    const int bonds = net_infra_bt_bond_count();
    if (bonds != s_bond_seen) {
        s_bond_seen = bonds;
        bond_rebuild();
    }
    const int nearby = net_infra_bt_scan_count();
    if (nearby != s_scan_seen) {
        s_scan_seen = nearby;
        nearby_rebuild();
    }

    const int64_t now = esp_timer_get_time();
    if (!st.bt_scanning && now - s_last_scan_us > 8LL * 1000000LL) {
        s_last_scan_us = now;
        net_infra_bt_scan_start();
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

    ui_section_label(s_scroll, "附近的蓝牙（持续扫描中）");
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
#if NET_AUTO_ENABLE_ON_PAGE
    s_auto_started = false;
#endif
    s_last_scan_us = esp_timer_get_time() - 8LL * 1000000LL;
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
    net_infra_bt_scan_stop();
    if (s_tick != NULL) {
        lv_timer_delete(s_tick);
        s_tick = NULL;
    }
    s_scroll = NULL;
    s_toggle_row = NULL;
    s_toggle_sw = NULL;
    s_bond_box = NULL;
    s_nearby_box = NULL;
    s_bond_seen = -1;
    s_scan_seen = -1;
#if NET_AUTO_ENABLE_ON_PAGE
    s_auto_started = false;
#endif
}

const ui_page_desc_t app_bt_page_desc = {
    .id = "bluetooth",
    .title = "蓝牙",
    .build = bt_build,
    .on_exit = bt_exit,
};
