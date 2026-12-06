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

typedef struct {
    wifi_ap_arg_t *ap;
    lv_obj_t *status_row;
    lv_timer_t *tick;
    char saved_ssid[33];
    bool has_saved;
} wifi_detail_ctx_t;

typedef struct {
    lv_obj_t *scroll;
    lv_obj_t *toggle_row;
    lv_obj_t *toggle_sw;
    lv_obj_t *saved_row;
    lv_obj_t *saved_row2;
    lv_obj_t *saved_empty;
    lv_obj_t *nearby_box;
    lv_timer_t *tick;
    int seen;
    bool was_scanning;
#if NET_AUTO_ENABLE_ON_PAGE
    bool auto_started;
#endif
    int64_t last_scan_us;
    char saved_ssid[33];
    char saved_pass[65];
    int8_t saved_rssi;
    char conn_ssid[33];
    int8_t conn_rssi;
} wifi_ctx_t;

static wifi_ctx_t *wifi_ctx_of(lv_obj_t *obj)
{
    if (obj == NULL) return NULL;
    lv_obj_t *scr = lv_obj_get_screen(obj);
    return (scr != NULL) ? (wifi_ctx_t *)lv_obj_get_user_data(scr) : NULL;
}

static void wifi_saved_load(char *ssid, size_t ssid_sz, char *pass, size_t pass_sz)
{
    pod_config_get_str("wifi_ssid", ssid, ssid_sz, "");
    if (pass != NULL && pass_sz > 0) {
        pod_config_get_str("wifi_pass", pass, pass_sz, "");
    }
}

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
    char saved_ssid[33], saved_pass[65];
    wifi_saved_load(saved_ssid, sizeof(saved_ssid), saved_pass, sizeof(saved_pass));
    if (strcmp(saved_ssid, ap->ssid) == 0 && saved_pass[0] != '\0') {
        net_infra_wifi_configure(ap->ssid, saved_pass);
        ui_toast_show("正在连接 WiFi…");
        return;
    }
    ui_input_open("WiFi 密码", "", 64, true, detail_password_done, (void *)ap);
}

static void detail_forget_cb(lv_event_t *e)
{
    lv_obj_t *row = (lv_obj_t *)lv_event_get_target(e);
    wifi_detail_ctx_t *dc = (wifi_detail_ctx_t *)lv_obj_get_user_data(row);
    if (dc == NULL || dc->ap == NULL) return;
    char saved_ssid[33];
    wifi_saved_load(saved_ssid, sizeof(saved_ssid), NULL, 0);
    if (saved_ssid[0] == '\0' || strcmp(saved_ssid, dc->ap->ssid) != 0) {
        ui_toast_show("该网络未保存");
        return;
    }
    pod_config_erase("wifi_ssid");
    pod_config_erase("wifi_pass");
    dc->saved_ssid[0] = '\0';
    dc->has_saved = false;
    if (dc->status_row != NULL) {
        ui_config_row_set_value(dc->status_row, "未保存");
    }
    ui_toast_show("已取消保存该网络");
}

static void detail_tick_cb(lv_timer_t *t)
{
    wifi_detail_ctx_t *dc = (wifi_detail_ctx_t *)lv_timer_get_user_data(t);
    if (dc == NULL || dc->ap == NULL || dc->status_row == NULL) return;
    net_status_t st;
    net_infra_get_status(&st);
    const char *state = "未保存";
    if (st.wifi_connected && strcmp(st.ssid, dc->ap->ssid) == 0) {
        state = "已连接";
    } else if (dc->has_saved && strcmp(dc->saved_ssid, dc->ap->ssid) == 0) {
        state = "已保存";
    }
    ui_config_row_set_value(dc->status_row, state);
}

static void detail_destroy(void *arg)
{
    free(arg);
}

static void wifi_detail_build(ui_page_t *page, void *arg)
{
    wifi_ap_arg_t *ap = (wifi_ap_arg_t *)arg;
    lv_obj_t *parent = ui_page_content(page);
    wifi_detail_ctx_t *dc = calloc(1, sizeof(*dc));
    if (dc != NULL) {
        dc->ap = ap;
        wifi_saved_load(dc->saved_ssid, sizeof(dc->saved_ssid), NULL, 0);
        dc->has_saved = (dc->saved_ssid[0] != '\0');
    }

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
    lv_obj_set_user_data(forget, dc);

    if (dc != NULL) {
        dc->status_row = status;
        dc->tick = lv_timer_create(detail_tick_cb, 1000, dc);
        lv_obj_set_user_data(ui_page_screen(page), dc);
        if (dc->tick != NULL) detail_tick_cb(dc->tick);
    }
}

static void wifi_detail_exit(ui_page_t *page)
{
    ui_input_close();
    lv_obj_t *scr = ui_page_screen(page);
    wifi_detail_ctx_t *dc = (wifi_detail_ctx_t *)lv_obj_get_user_data(scr);
    if (dc != NULL) {
        if (dc->tick != NULL) {
            lv_timer_delete(dc->tick);
            dc->tick = NULL;
        }
        free(dc);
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
    wifi_ctx_t *ctx = wifi_ctx_of((lv_obj_t *)lv_event_get_target(e));
    if (ctx == NULL) return;
    open_detail(ctx->conn_ssid, true, ctx->conn_rssi);
}

static void saved_row2_cb(lv_event_t *e)
{
    wifi_ctx_t *ctx = wifi_ctx_of((lv_obj_t *)lv_event_get_target(e));
    if (ctx == NULL) return;
    open_detail(ctx->saved_ssid, ctx->saved_pass[0] != '\0', ctx->saved_rssi);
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

static void nearby_rebuild(wifi_ctx_t *ctx)
{
    if (ctx == NULL || ctx->nearby_box == NULL) return;
    const int32_t y = ctx->scroll ? lv_obj_get_scroll_y(ctx->scroll) : 0;
    lv_obj_clean(ctx->nearby_box);

    net_status_t st;
    net_infra_get_status(&st);
    if (!st.wifi_on) {
        ui_section_label(ctx->nearby_box, "WiFi 已关闭 · 请开启");
        if (ctx->scroll) lv_obj_scroll_to_y(ctx->scroll, y, LV_ANIM_OFF);
        return;
    }

    const int n = net_infra_wifi_scan_count();
    for (int i = 0; i < n; i++) {
        net_wifi_ap_t ap;
        if (!net_infra_wifi_scan_get(i, &ap)) continue;
        char right[24];
        snprintf(right, sizeof(right), "%d dBm", (int)ap.rssi);
        lv_obj_t *row = ui_list_row(ctx->nearby_box, ap.ssid, right, nearby_row_cb);
        lv_obj_set_user_data(row, (void *)(uintptr_t)i);
    }
    if (n == 0) {
        ui_section_label(ctx->nearby_box, "正在扫描…");
    }
    if (ctx->scroll) lv_obj_scroll_to_y(ctx->scroll, y, LV_ANIM_OFF);
}

static void toggle_cb(lv_event_t *e)
{
    wifi_ctx_t *ctx = wifi_ctx_of((lv_obj_t *)lv_event_get_target(e));
    if (ctx == NULL) return;
    net_status_t st;
    net_infra_get_status(&st);
    const bool on = !st.wifi_on;
#if NET_AUTO_ENABLE_ON_PAGE
    ctx->auto_started = true;
#endif
    net_infra_wifi_set(on);
    ui_toggle_row_set(ctx->toggle_sw, on);
    ctx->seen = -1;
    nearby_rebuild(ctx);
    ui_toast_show(on ? "正在开启 WiFi…" : "WiFi 已关闭");
}

static void tick_cb(lv_timer_t *t)
{
    wifi_ctx_t *ctx = (wifi_ctx_t *)lv_timer_get_user_data(t);
    if (ctx == NULL || ctx->scroll == NULL) return;
    net_status_t st;
    net_infra_get_status(&st);

    if (ctx->toggle_row != NULL) {
        char val[64];
        if (!st.wifi_on) {
            snprintf(val, sizeof(val), "关闭");
        } else if (st.wifi_connected) {
            snprintf(val, sizeof(val), "已连接 · %s",
                     st.ip[0] ? st.ip : "获取 IP…");
        } else {
            snprintf(val, sizeof(val), "开启 · 正在连接…");
        }
        ui_config_row_set_value(ctx->toggle_row, val);
        ui_toggle_row_set(ctx->toggle_sw, st.wifi_on);
    }

    char ssid[33], pass[65];
    wifi_saved_load(ssid, sizeof(ssid), pass, sizeof(pass));
    snprintf(ctx->saved_ssid, sizeof(ctx->saved_ssid), "%s", ssid);
    snprintf(ctx->saved_pass, sizeof(ctx->saved_pass), "%s", pass);

    const bool has_saved = ssid[0] != '\0';
    const bool connected = st.wifi_connected;
    const bool saved_same = connected && has_saved && strcmp(st.ssid, ssid) == 0;
    if (connected) {
        snprintf(ctx->conn_ssid, sizeof(ctx->conn_ssid), "%s", st.ssid);
        ctx->conn_rssi = st.rssi;
    }

    if (ctx->saved_row != NULL) {
        if (connected) {
            lv_obj_clear_flag(ctx->saved_row, LV_OBJ_FLAG_HIDDEN);
            lv_obj_t *l = lv_obj_get_child(ctx->saved_row, 0);
            lv_obj_t *r = lv_obj_get_child(ctx->saved_row, 1);
            if (l && strcmp(lv_label_get_text(l), st.ssid) != 0) lv_label_set_text(l, st.ssid);
            if (r && strcmp(lv_label_get_text(r), "已连接") != 0) lv_label_set_text(r, "已连接");
        } else {
            lv_obj_add_flag(ctx->saved_row, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (ctx->saved_row2 != NULL) {
        if (has_saved && !saved_same) {
            lv_obj_clear_flag(ctx->saved_row2, LV_OBJ_FLAG_HIDDEN);
            lv_obj_t *l = lv_obj_get_child(ctx->saved_row2, 0);
            lv_obj_t *r = lv_obj_get_child(ctx->saved_row2, 1);
            if (l && strcmp(lv_label_get_text(l), ssid) != 0) lv_label_set_text(l, ssid);
            if (r && strcmp(lv_label_get_text(r), "已保存") != 0) lv_label_set_text(r, "已保存");
            ctx->saved_rssi = scan_rssi_for(ssid);
        } else {
            lv_obj_add_flag(ctx->saved_row2, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (ctx->saved_empty != NULL) {
        if (connected || has_saved) lv_obj_add_flag(ctx->saved_empty, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_clear_flag(ctx->saved_empty, LV_OBJ_FLAG_HIDDEN);
    }

#if NET_AUTO_ENABLE_ON_PAGE
    if (!st.wifi_on && !ctx->auto_started) {
        ctx->auto_started = true;
        net_infra_wifi_set(true);
    }
#endif
    if (!st.wifi_on) {
        ctx->seen = -1;
        ctx->was_scanning = false;
        return;
    }

    const int n = net_infra_wifi_scan_count();
    const bool scan_done = ctx->was_scanning && !st.wifi_scanning;
    ctx->was_scanning = st.wifi_scanning;
    if (n != ctx->seen || scan_done) {
        ctx->seen = n;
        nearby_rebuild(ctx);
    }

    const int64_t now = esp_timer_get_time();
    if (!st.wifi_scanning && now - ctx->last_scan_us > 8LL * 1000000LL) {
        ctx->last_scan_us = now;
        net_infra_wifi_scan_start();
    }
}

static void wifi_screen_delete_cb(lv_event_t *e)
{
    lv_obj_t *scr = (lv_obj_t *)lv_event_get_target(e);
    wifi_ctx_t *ctx = (wifi_ctx_t *)lv_obj_get_user_data(scr);
    if (ctx != NULL) {
        if (ctx->tick != NULL) {
            lv_timer_delete(ctx->tick);
            ctx->tick = NULL;
        }
        free(ctx);
        lv_obj_set_user_data(scr, NULL);
    }
}

static void wifi_build(ui_page_t *page, void *arg)
{
    (void)arg;
    lv_obj_t *parent = ui_page_content(page);
    wifi_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (ctx == NULL) return;
    lv_obj_t *scr = ui_page_screen(page);
    lv_obj_set_user_data(scr, ctx);
    lv_obj_add_event_cb(scr, wifi_screen_delete_cb, LV_EVENT_DELETE, NULL);

    ctx->scroll = lv_obj_create(parent);
    lv_obj_set_size(ctx->scroll, UI_SCREEN_W, UI_SCREEN_H - UI_HEADER_H);
    lv_obj_set_pos(ctx->scroll, 0, 0);
    lv_obj_set_style_bg_opa(ctx->scroll, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ctx->scroll, 0, 0);
    lv_obj_set_style_radius(ctx->scroll, 0, 0);
    lv_obj_set_style_pad_left(ctx->scroll, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(ctx->scroll, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_top(ctx->scroll, 2, 0);
    lv_obj_set_style_pad_bottom(ctx->scroll, 16, 0);
    lv_obj_set_style_pad_row(ctx->scroll, UI_ROW_GAP, 0);
    lv_obj_set_scroll_dir(ctx->scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(ctx->scroll, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(ctx->scroll, lv_color_hex(0x333333),
                              LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(ctx->scroll, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(ctx->scroll, 4, LV_PART_SCROLLBAR);
    lv_obj_set_flex_flow(ctx->scroll, LV_FLEX_FLOW_COLUMN);

    ctx->toggle_row = ui_toggle_row(ctx->scroll, "WiFi", "关闭", false, toggle_cb,
                                    &ctx->toggle_sw);

    ui_section_label(ctx->scroll, "已连接 / 已保存");
    ctx->saved_row = ui_list_row(ctx->scroll, "", "", saved_row_cb);
    ctx->saved_row2 = ui_list_row(ctx->scroll, "", "", saved_row2_cb);
    ctx->saved_empty = ui_section_label(ctx->scroll, "暂无已保存网络");
    lv_obj_add_flag(ctx->saved_row, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(ctx->saved_row2, LV_OBJ_FLAG_HIDDEN);

    ui_section_label(ctx->scroll, "附近的 WiFi（持续扫描中）");
    ctx->nearby_box = lv_obj_create(ctx->scroll);
    lv_obj_remove_flag(ctx->nearby_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_width(ctx->nearby_box, LV_PCT(100));
    lv_obj_set_height(ctx->nearby_box, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(ctx->nearby_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ctx->nearby_box, 0, 0);
    lv_obj_set_style_radius(ctx->nearby_box, 0, 0);
    lv_obj_set_style_pad_all(ctx->nearby_box, 0, 0);
    lv_obj_set_style_pad_row(ctx->nearby_box, UI_ROW_GAP, 0);
    lv_obj_set_flex_flow(ctx->nearby_box, LV_FLEX_FLOW_COLUMN);

    ctx->seen = -1;
    ctx->last_scan_us = esp_timer_get_time() - 8LL * 1000000LL;
    nearby_rebuild(ctx);

    ctx->tick = lv_timer_create(tick_cb, 500, ctx);
    if (ctx->tick != NULL) tick_cb(ctx->tick);
    ESP_LOGI(TAG, "wifi page built");
}

static void wifi_exit(ui_page_t *page)
{
    net_infra_wifi_scan_stop();
    lv_obj_t *scr = ui_page_screen(page);
    wifi_ctx_t *ctx = (scr != NULL) ? (wifi_ctx_t *)lv_obj_get_user_data(scr) : NULL;
    if (ctx != NULL && ctx->tick != NULL) {
        lv_timer_delete(ctx->tick);
        ctx->tick = NULL;
    }
}

const ui_page_desc_t app_wifi_page_desc = {
    .id = "wifi",
    .title = "WiFi",
    .build = wifi_build,
    .on_exit = wifi_exit,
};
