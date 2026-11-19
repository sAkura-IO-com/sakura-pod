/**
 * @file app_wifi.c
 * @brief WiFi：总开关 / 已连接与已保存 / 附近网络（整页滚动，条目 100 高）
 */
#include "core/ui/apps/app_wifi.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "core/api/pod_config.h"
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

static const char *TAG = "app_wifi";

typedef struct {
    char ssid[33];
    bool secure;
    int8_t rssi;
} wifi_ap_arg_t;

static lv_obj_t *s_scroll;
static lv_obj_t *s_toggle_row;
static lv_obj_t *s_toggle_sw;
static lv_obj_t *s_saved_row;
static lv_obj_t *s_saved_row2;
static lv_obj_t *s_saved_empty;
static lv_obj_t *s_nearby_box;
static lv_timer_t *s_tick;
static int s_seen = -1;
#if NET_AUTO_ENABLE_ON_PAGE
static bool s_auto_started;
#endif
static int64_t s_last_scan_us;

static char s_saved_ssid[33];
static char s_saved_pass[65];
static int8_t s_saved_rssi;
static char s_conn_ssid[33];
static int8_t s_conn_rssi;

/* ------------------------------------------------------------------ */
/* 详情页                                                              */
/* ------------------------------------------------------------------ */

static void detail_password_done(const char *text, bool accepted, void *ctx)
{
    const wifi_ap_arg_t *ap = (const wifi_ap_arg_t *)ctx;
    if (!accepted || ap == NULL) return;
    net_infra_wifi_configure(ap->ssid, text);
    ui_toast_show("正在连接 WiFi…");
}

static void detail_connect_cb(lv_event_t *e)
{
    const wifi_ap_arg_t *ap =
        (const wifi_ap_arg_t *)lv_obj_get_user_data(lv_event_get_target(e));
    if (ap == NULL) return;
    net_status_t st;
    net_infra_get_status(&st);
    if (st.wifi_connected && strcmp(st.ssid, ap->ssid) == 0) {
        ui_toast_show("已经连接到这个网络");
        return;
    }
    if (!ap->secure) {
        net_infra_wifi_configure(ap->ssid, "");
        ui_toast_show("正在连接 WiFi…");
        return;
    }
    if (strcmp(s_saved_ssid, ap->ssid) == 0 && s_saved_pass[0] != '\0') {
        net_infra_wifi_configure(ap->ssid, s_saved_pass);
        ui_toast_show("正在连接 WiFi…");
        return;
    }
    ui_input_open("WiFi 密码", "", 64, true, detail_password_done, (void *)ap);
}

static void detail_forget_cb(lv_event_t *e)
{
    (void)e;
    pod_config_erase("wifi_ssid");
    pod_config_erase("wifi_pass");
    s_saved_ssid[0] = '\0';
    s_saved_pass[0] = '\0';
    ui_toast_show("已取消保存该网络");
}

static void detail_tick_cb(lv_timer_t *t)
{
    lv_obj_t *row = (lv_obj_t *)lv_timer_get_user_data(t);
    if (row == NULL) return;
    lv_obj_t *v = lv_obj_get_child(row, 1);
    if (v == NULL) return;
    net_status_t st;
    net_infra_get_status(&st);
    const char *state = "未保存";
    if (st.wifi_connected) {
        state = "已连接";
    } else {
        char ssid[33], pass[65];
        pod_config_get_str("wifi_ssid", ssid, sizeof(ssid), "");
        pod_config_get_str("wifi_pass", pass, sizeof(pass), "");
        if (ssid[0] != '\0' && pass[0] != '\0') state = "已保存";
    }
    lv_label_set_text(v, state);
}

static void detail_destroy(void *arg)
{
    free(arg);
}

static void wifi_detail_build(ui_page_t *page, void *arg)
{
    wifi_ap_arg_t *ap = (wifi_ap_arg_t *)arg;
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
    lv_obj_set_style_bg_color(list, lv_color_hex(0x333333), LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(list, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(list, 4, LV_PART_SCROLLBAR);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);

    ui_config_row(list, "网络名称", ap != NULL ? ap->ssid : "--", NULL);
    char buf[48];
    snprintf(buf, sizeof(buf), "%s · %d dBm",
             ap != NULL && ap->secure ? "加密" : "开放",
             ap != NULL ? (int)ap->rssi : 0);
    ui_config_row(list, "信号与安全", buf, NULL);
    lv_obj_t *status = ui_config_row(list, "状态", "未保存", NULL);

    lv_obj_t *connect = ui_menu_row(list, LV_SYMBOL_WIFI, 0x0EA5E9, 0x06B6D4,
                                    "连接", detail_connect_cb);
    lv_obj_set_user_data(connect, ap);
    lv_obj_t *forget = ui_menu_row(list, LV_SYMBOL_TRASH, 0xEF4444, 0xF97316,
                                   "取消保存", detail_forget_cb);
    lv_obj_set_user_data(forget, ap);

    lv_timer_t *t = lv_timer_create(detail_tick_cb, 1000, status);
    lv_obj_set_user_data(ui_page_screen(page), t);
    detail_tick_cb(t);
}

static void wifi_detail_exit(ui_page_t *page)
{
    lv_obj_t *scr = ui_page_screen(page);
    lv_timer_t *t = (lv_timer_t *)lv_obj_get_user_data(scr);
    if (t != NULL) {
        lv_timer_delete(t);
        lv_obj_set_user_data(scr, NULL);
    }
}

static const ui_page_desc_t k_wifi_detail_page = {
    .id = "wifi_detail",
    .title = "网络详情",
    .build = wifi_detail_build,
    .on_exit = wifi_detail_exit,
    .on_destroy = detail_destroy,
};

/* ------------------------------------------------------------------ */
/* 主页面                                                              */
/* ------------------------------------------------------------------ */

static void open_detail(const char *ssid, bool secure, int8_t rssi)
{
    wifi_ap_arg_t *ap = calloc(1, sizeof(*ap));
    if (ap == NULL) return;
    snprintf(ap->ssid, sizeof(ap->ssid), "%s", ssid);
    ap->secure = secure;
    ap->rssi = rssi;
    if (ui_page_open(&k_wifi_detail_page, ap) == NULL) free(ap);
}

static void nearby_row_cb(lv_event_t *e)
{
    lv_obj_t *row = (lv_obj_t *)lv_event_get_target(e);
    const uint32_t idx = (uint32_t)(uintptr_t)lv_obj_get_user_data(row);
    net_wifi_ap_t ap;
    if (!net_infra_wifi_scan_get((int)idx, &ap)) return;
    open_detail(ap.ssid, ap.secure, ap.rssi);
}

static void saved_row_cb(lv_event_t *e)
{
    (void)e;
    open_detail(s_conn_ssid, true, s_conn_rssi);
}

static void saved_row2_cb(lv_event_t *e)
{
    (void)e;
    open_detail(s_saved_ssid, s_saved_pass[0] != '\0', s_saved_rssi);
}

static int8_t scan_rssi_for(const char *ssid)
{
    const int n = net_infra_wifi_scan_count();
    for (int i = 0; i < n; i++) {
        net_wifi_ap_t ap;
        if (net_infra_wifi_scan_get(i, &ap) && strcmp(ap.ssid, ssid) == 0) {
            return ap.rssi;
        }
    }
    return 0;
}

static void nearby_rebuild(void)
{
    if (s_nearby_box == NULL) return;
    const int32_t y = s_scroll ? lv_obj_get_scroll_y(s_scroll) : 0;
    lv_obj_clean(s_nearby_box);

    net_status_t st;
    net_infra_get_status(&st);
    if (!st.wifi_on) {
        ui_section_label(s_nearby_box, "WiFi 已关闭 · 请开启");
        if (s_scroll) lv_obj_scroll_to_y(s_scroll, y, LV_ANIM_OFF);
        return;
    }

    const int n = net_infra_wifi_scan_count();
    for (int i = 0; i < n; i++) {
        net_wifi_ap_t ap;
        if (!net_infra_wifi_scan_get(i, &ap)) continue;
        char right[24];
        snprintf(right, sizeof(right), "%d dBm", (int)ap.rssi);
        lv_obj_t *row = ui_list_row(s_nearby_box, ap.ssid, right, nearby_row_cb);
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
    const bool on = !st.wifi_on;
#if NET_AUTO_ENABLE_ON_PAGE
    s_auto_started = true;
#endif
    net_infra_wifi_set(on);
    ui_toggle_row_set(s_toggle_sw, on);
    s_seen = -1;
    nearby_rebuild();
    ui_toast_show(on ? "正在开启 WiFi…" : "WiFi 已关闭");
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;
    net_status_t st;
    net_infra_get_status(&st);

    if (s_toggle_row != NULL) {
        char val[64];
        if (!st.wifi_on) {
            snprintf(val, sizeof(val), "关闭");
        } else if (st.wifi_connected) {
            snprintf(val, sizeof(val), "已连接 · %s",
                     st.ip[0] ? st.ip : "获取 IP…");
        } else {
            snprintf(val, sizeof(val), "开启 · 正在连接…");
        }
        ui_config_row_set_value(s_toggle_row, val);
        ui_toggle_row_set(s_toggle_sw, st.wifi_on);
    }

    char ssid[33], pass[65];
    pod_config_get_str("wifi_ssid", ssid, sizeof(ssid), "");
    pod_config_get_str("wifi_pass", pass, sizeof(pass), "");
    snprintf(s_saved_ssid, sizeof(s_saved_ssid), "%s", ssid);
    snprintf(s_saved_pass, sizeof(s_saved_pass), "%s", pass);

    const bool has_saved = ssid[0] != '\0';
    const bool connected = st.wifi_connected;
    const bool saved_same = connected && has_saved && strcmp(st.ssid, ssid) == 0;
    if (connected) {
        snprintf(s_conn_ssid, sizeof(s_conn_ssid), "%s", st.ssid);
        s_conn_rssi = st.rssi;
    }

    if (s_saved_row != NULL) {
        if (connected) {
            lv_obj_clear_flag(s_saved_row, LV_OBJ_FLAG_HIDDEN);
            lv_obj_t *l = lv_obj_get_child(s_saved_row, 0);
            lv_obj_t *r = lv_obj_get_child(s_saved_row, 1);
            if (l) lv_label_set_text(l, st.ssid);
            if (r) lv_label_set_text(r, "已连接");
        } else {
            lv_obj_add_flag(s_saved_row, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (s_saved_row2 != NULL) {
        if (has_saved && !saved_same) {
            lv_obj_clear_flag(s_saved_row2, LV_OBJ_FLAG_HIDDEN);
            lv_obj_t *l = lv_obj_get_child(s_saved_row2, 0);
            lv_obj_t *r = lv_obj_get_child(s_saved_row2, 1);
            if (l) lv_label_set_text(l, ssid);
            if (r) lv_label_set_text(r, "已保存");
            s_saved_rssi = scan_rssi_for(ssid);
        } else {
            lv_obj_add_flag(s_saved_row2, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (s_saved_empty != NULL) {
        if (connected || has_saved) lv_obj_add_flag(s_saved_empty, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_clear_flag(s_saved_empty, LV_OBJ_FLAG_HIDDEN);
    }

    #if NET_AUTO_ENABLE_ON_PAGE
    if (!st.wifi_on && !s_auto_started) {
        s_auto_started = true;
        net_infra_wifi_set(true);
    }
#endif
    if (!st.wifi_on) {
        s_seen = -1;
        return;
    }

    const int n = net_infra_wifi_scan_count();
    if (n != s_seen) {
        s_seen = n;
        nearby_rebuild();
    }

    const int64_t now = esp_timer_get_time();
    if (!st.wifi_scanning && now - s_last_scan_us > 8LL * 1000000LL) {
        s_last_scan_us = now;
        net_infra_wifi_scan_start();
    }
}

static void wifi_build(ui_page_t *page, void *arg)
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

    s_toggle_row = ui_toggle_row(s_scroll, "WiFi", "关闭", false, toggle_cb,
                                 &s_toggle_sw);

    ui_section_label(s_scroll, "已连接 / 已保存");
    s_saved_row = ui_list_row(s_scroll, "", "", saved_row_cb);
    s_saved_row2 = ui_list_row(s_scroll, "", "", saved_row2_cb);
    s_saved_empty = ui_section_label(s_scroll, "暂无已保存网络");
    lv_obj_add_flag(s_saved_row, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_saved_row2, LV_OBJ_FLAG_HIDDEN);

    ui_section_label(s_scroll, "附近的 WiFi（持续扫描中）");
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

    s_seen = -1;
#if NET_AUTO_ENABLE_ON_PAGE
    s_auto_started = false;
#endif
    s_last_scan_us = esp_timer_get_time() - 8LL * 1000000LL;
    nearby_rebuild();

    if (s_tick != NULL) lv_timer_delete(s_tick);
    s_tick = lv_timer_create(tick_cb, 500, NULL);
    tick_cb(NULL);
    ESP_LOGI(TAG, "wifi page built");
}

static void wifi_exit(ui_page_t *page)
{
    (void)page;
    net_infra_wifi_scan_stop();
    if (s_tick != NULL) {
        lv_timer_delete(s_tick);
        s_tick = NULL;
    }
    s_scroll = NULL;
    s_toggle_row = NULL;
    s_toggle_sw = NULL;
    s_saved_row = NULL;
    s_saved_row2 = NULL;
    s_saved_empty = NULL;
    s_nearby_box = NULL;
    s_seen = -1;
#if NET_AUTO_ENABLE_ON_PAGE
    s_auto_started = false;
#endif
}

const ui_page_desc_t app_wifi_page_desc = {
    .id = "wifi",
    .title = "WiFi",
    .build = wifi_build,
    .on_exit = wifi_exit,
};
