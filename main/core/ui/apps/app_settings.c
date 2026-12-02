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

static lv_obj_t *s_blind_sw;
static lv_obj_t *s_batt_sw;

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
    const bool on = !pod_power_get_blind_op();
    pod_power_set_blind_op(on);
    ui_config_row_set_value((lv_obj_t *)lv_event_get_target(e),
                            on ? "息屏手势控制" : "关闭");
    ui_toggle_row_set(s_blind_sw, on);
}

static void batt_row_cb(lv_event_t *e)
{
    const bool on = !pod_power_get_batt_care();
    pod_power_set_batt_care(on);
    ui_config_row_set_value((lv_obj_t *)lv_event_get_target(e),
                            on ? "充电上限约 4.1V" : "标准 4.2V");
    ui_toggle_row_set(s_batt_sw, on);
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

    char buf[64];
    pod_battery_t bat;
    if (pod_power_battery(&bat) && bat.percent != 0xFF) {
        snprintf(buf, sizeof(buf), "电量 %u%% · %s", (unsigned)bat.percent,
                 bat.charging ? "充电中" : bat.vbus ? "已接电源" : "未充电");
    } else {
        snprintf(buf, sizeof(buf), "电池信息不可用");
    }
    ui_config_row(list, "电池状态", buf, NULL);

    const uint32_t bright = config_store_get_brightness();
    snprintf(buf, sizeof(buf), "当前 %u%%", (unsigned)(bright * 100u / 255u));
    ui_config_row(list, "显示亮度", buf, NULL);

    ui_config_row(list, "应用列表布局",
                  ui_app_layout() == UI_APP_LAYOUT_GRID ? "图标网格"
                                                        : "单列列表",
                  layout_row_cb);

    const uint32_t off = pod_power_get_auto_off_s();
    const char *off_name = off == 15 ? "15 秒" : off == 30 ? "30 秒"
                            : off == 60 ? "60 秒" : "不自动息屏";
    ui_config_row(list, "自动息屏", off_name, auto_off_row_cb);

    const uint32_t sm = pod_power_get_sleep_min();
    if (sm == 0) {
        snprintf(buf, sizeof(buf), "关闭");
    } else {
        snprintf(buf, sizeof(buf), "%u 分钟", (unsigned)sm);
    }
    ui_config_row(list, "睡眠定时", buf, sleep_row_cb);

    lv_obj_t *blind = ui_toggle_row(list, "盲操模式",
                                    pod_power_get_blind_op()
                                        ? "息屏手势控制"
                                        : "关闭",
                                    pod_power_get_blind_op(), blind_row_cb,
                                    &s_blind_sw);
    (void)blind;
    lv_obj_t *batt = ui_toggle_row(list, "电池保护",
                                   pod_power_get_batt_care()
                                       ? "充电上限约 4.1V"
                                       : "标准 4.2V",
                                   pod_power_get_batt_care(), batt_row_cb,
                                   &s_batt_sw);
    (void)batt;

    ui_menu_row(list, LV_SYMBOL_WIFI, 0x0EA5E9, 0x06B6D4, "WiFi", wifi_row_cb);
    ui_menu_row(list, LV_SYMBOL_LIST, 0x8B5CF6, 0xD946EF, "关于本机",
                about_row_cb);

}

const ui_page_desc_t app_settings_page_desc = {
    .id = "settings",
    .title = "设置",
    .build = settings_build,
};
