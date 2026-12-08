/**
 * @file app_settings.c
 * @brief 设置：统一菜单/配置行样式
 */
#include "core/ui/apps/app_settings.h"

#include <stdio.h>

#include "core/api/pod_power.h"
#include "core/api/pod_ui.h"
#include "core/hardware/display.h"
#include "core/storage/config_store.h"
#include "core/ui/pages/page_app_list.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_gesture.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_toast.h"
#include "core/ui/ui_widget.h"
#include "core/net/net_log.h"

typedef struct {
    lv_obj_t *bat_row;
    lv_obj_t *bright_row;
    lv_obj_t *layout_row;
    lv_obj_t *auto_off_row;
    lv_obj_t *sleep_row;
    lv_obj_t *blind_row;
    lv_obj_t *batt_row;
    lv_obj_t *netlog_row;
} settings_ctx_t;

static void settings_screen_delete_cb(lv_event_t *e)
{
    lv_obj_t *scr = (lv_obj_t *)lv_event_get_target(e);
    settings_ctx_t *ctx = (settings_ctx_t *)lv_obj_get_user_data(scr);
    if (ctx != NULL) {
        free(ctx);
        lv_obj_set_user_data(scr, NULL);
    }
}

static void settings_refresh(settings_ctx_t *ctx)
{
    if (ctx == NULL) return;
    char buf[64];
    pod_battery_t bat;
    if (ctx->bat_row != NULL) {
        if (pod_power_battery(&bat) && bat.percent != 0xFF) {
            snprintf(buf, sizeof(buf), "电量 %u%% · %s", (unsigned)bat.percent,
                     bat.charging ? "充电中" : bat.vbus ? "已接电源" : "未充电");
        } else {
            snprintf(buf, sizeof(buf), "电池信息不可用");
        }
        ui_config_row_set_value(ctx->bat_row, buf);
    }
    if (ctx->bright_row != NULL) {
        const uint32_t bright = config_store_get_brightness();
        snprintf(buf, sizeof(buf), "当前 %u%%", (unsigned)(bright * 100u / 255u));
        ui_config_row_set_value(ctx->bright_row, buf);
    }
    if (ctx->layout_row != NULL) {
        ui_config_row_set_value(ctx->layout_row,
                                ui_app_layout() == UI_APP_LAYOUT_GRID ? "图标网格" : "单列列表");
    }
    if (ctx->auto_off_row != NULL) {
        const uint32_t off = pod_power_get_auto_off_s();
        const char *off_name = off == 15 ? "15 秒" : off == 30 ? "30 秒"
                                : off == 60 ? "60 秒" : "不自动息屏";
        ui_config_row_set_value(ctx->auto_off_row, off_name);
    }
    if (ctx->sleep_row != NULL) {
        const uint32_t sm = pod_power_get_sleep_min();
        if (sm == 0) snprintf(buf, sizeof(buf), "关闭");
        else snprintf(buf, sizeof(buf), "%u 分钟", (unsigned)sm);
        ui_config_row_set_value(ctx->sleep_row, buf);
    }
    if (ctx->blind_row != NULL) {
        const bool bon = pod_power_get_blind_op();
        ui_config_row_set_value(ctx->blind_row, bon ? "息屏手势控制" : "关闭");
        ui_toggle_row_set(lv_obj_get_child(ctx->blind_row, 1), bon);
    }
    if (ctx->batt_row != NULL) {
        const bool con = pod_power_get_batt_care();
        ui_config_row_set_value(ctx->batt_row, con ? "充电上限约 4.1V" : "标准 4.2V");
        ui_toggle_row_set(lv_obj_get_child(ctx->batt_row, 1), con);
    }
    if (ctx->netlog_row != NULL) {
        const bool on = net_log_get_enabled();
        if (on) {
            snprintf(buf, sizeof(buf), "推送至 %s", net_log_target_host());
        } else {
            snprintf(buf, sizeof(buf), "关闭");
        }
        ui_config_row_set_value(ctx->netlog_row, buf);
        ui_toggle_row_set(lv_obj_get_child(ctx->netlog_row, 1), on);
    }
}

static void layout_row_cb(lv_event_t *e)
{
    lv_obj_t *row = (lv_obj_t *)lv_event_get_target(e);
    const ui_app_layout_t next = (ui_app_layout() == UI_APP_LAYOUT_GRID)
                                     ? UI_APP_LAYOUT_LIST
                                     : UI_APP_LAYOUT_GRID;
    page_app_list_set_layout(next);
    ui_config_row_set_value(row, next == UI_APP_LAYOUT_GRID ? "图标网格"
                                                            : "单列列表");
}

static void auto_off_row_cb(lv_event_t *e)
{
    static const uint32_t vals[] = { 15, 30, 60, 0 };
    static const char *const names[] = { "15 秒", "30 秒", "60 秒", "不自动息屏" };
    const uint32_t cur = pod_power_get_auto_off_s();
    uint8_t idx = 1;
    for (uint8_t i = 0; i < 4; i++) {
        if (vals[i] == cur) { idx = i; break; }
    }
    idx = (uint8_t)((idx + 1) % 4);
    pod_power_set_auto_off_s(vals[idx]);
    ui_config_row_set_value((lv_obj_t *)lv_event_get_target(e), names[idx]);
}

static void sleep_row_cb(lv_event_t *e)
{
    static const uint32_t vals[] = { 0, 30, 45, 60 };
    static const char *const names[] = { "关闭", "30 分钟", "45 分钟", "60 分钟" };
    const uint32_t cur = pod_power_get_sleep_min();
    uint8_t idx = 0;
    for (uint8_t i = 0; i < 4; i++) {
        if (vals[i] == cur) { idx = i; break; }
    }
    idx = (uint8_t)((idx + 1) % 4);
    pod_power_set_sleep_min(vals[idx]);
    ui_config_row_set_value((lv_obj_t *)lv_event_get_target(e), names[idx]);
}

static void blind_row_cb(lv_event_t *e)
{
    lv_obj_t *row = (lv_obj_t *)lv_event_get_target(e);
    const bool on = !pod_power_get_blind_op();
    pod_power_set_blind_op(on);
    ui_config_row_set_value(row, on ? "息屏手势控制" : "关闭");
    ui_toggle_row_set(lv_obj_get_child(row, 1), on);
}

static void batt_row_cb(lv_event_t *e)
{
    lv_obj_t *row = (lv_obj_t *)lv_event_get_target(e);
    const bool on = !pod_power_get_batt_care();
    pod_power_set_batt_care(on);
    ui_config_row_set_value(row, on ? "充电上限约 4.1V" : "标准 4.2V");
    ui_toggle_row_set(lv_obj_get_child(row, 1), on);
}

static void netlog_row_cb(lv_event_t *e)
{
    lv_obj_t *row = (lv_obj_t *)lv_event_get_target(e);
    const bool on = !net_log_get_enabled();
    net_log_set_enabled(on);
    char buf[64];
    if (on) {
        snprintf(buf, sizeof(buf), "推送至 %s", net_log_target_host());
    } else {
        snprintf(buf, sizeof(buf), "关闭");
    }
    ui_config_row_set_value(row, buf);
    ui_toggle_row_set(lv_obj_get_child(row, 1), on);
}

static void wifi_row_cb(lv_event_t *e)
{
    pod_ui_open_app("wifi");
}

static void about_row_cb(lv_event_t *e)
{
    pod_ui_open_app("about");
}

static void settings_build(ui_page_t *page, void *arg)
{
    (void)arg;
    lv_obj_t *parent = ui_page_content(page);
    settings_ctx_t *ctx = calloc(1, sizeof(*ctx));
    lv_obj_t *scr = ui_page_screen(page);
    if (ctx != NULL && scr != NULL) {
        lv_obj_set_user_data(scr, ctx);
        lv_obj_add_event_cb(scr, settings_screen_delete_cb, LV_EVENT_DELETE, NULL);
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

    lv_obj_t *bat_row = ui_config_row(list, "电池状态", "", NULL);
    lv_obj_t *bright_row = ui_config_row(list, "显示亮度", "", NULL);
    lv_obj_t *layout_row = ui_config_row(list, "应用列表布局", "", layout_row_cb);
    lv_obj_t *auto_off_row = ui_config_row(list, "自动息屏", "", auto_off_row_cb);
    lv_obj_t *sleep_row = ui_config_row(list, "睡眠定时", "", sleep_row_cb);
    lv_obj_t *blind_row = ui_toggle_row(list, "盲操模式", "关闭", false,
                                        blind_row_cb, NULL);
    lv_obj_t *batt_row = ui_toggle_row(list, "电池保护", "标准 4.2V", false,
                                       batt_row_cb, NULL);
    lv_obj_t *netlog_row = ui_toggle_row(list, "网络日志", "关闭", false,
                                         netlog_row_cb, NULL);
    if (ctx != NULL) {
        ctx->bat_row = bat_row;
        ctx->bright_row = bright_row;
        ctx->layout_row = layout_row;
        ctx->auto_off_row = auto_off_row;
        ctx->sleep_row = sleep_row;
        ctx->blind_row = blind_row;
        ctx->batt_row = batt_row;
        ctx->netlog_row = netlog_row;
        settings_refresh(ctx);
    }

    ui_menu_row(list, LV_SYMBOL_WIFI, 0x0EA5E9, 0x06B6D4, "WiFi", wifi_row_cb);
    ui_menu_row(list, LV_SYMBOL_LIST, 0x8B5CF6, 0xD946EF, "关于本机",
                about_row_cb);
}

static void settings_on_enter(ui_page_t *page)
{
    lv_obj_t *scr = ui_page_screen(page);
    if (scr != NULL) {
        settings_refresh((settings_ctx_t *)lv_obj_get_user_data(scr));
    }
}

const ui_page_desc_t app_settings_page_desc = {
    .id = "settings",
    .title = "设置",
    .build = settings_build,
    .on_enter = settings_on_enter,
};
