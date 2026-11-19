/**
 * @file app_settings.c
 * @brief 设置应用：大行高列表（含应用列表布局切换）
 */
#include "core/ui/apps/app_settings.h"

#include "core/ui/pages/page_app_list.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_gesture.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_toast.h"
#include "core/ui/ui_widget.h"

static void settings_row(lv_obj_t *parent, const char *title, const char *value)
{
    lv_obj_t *row = ui_row(parent, NULL);
    ui_label(row, title, ui_font_body(), UI_COLOR_TEXT);
    ui_label(row, value, ui_font_caption(), UI_COLOR_TEXT_2);
}

static void layout_row_cb(lv_event_t *e)
{
    if (ui_gesture_did_drag()) {
        return;
    }
    lv_obj_t *row = (lv_obj_t *)lv_event_get_target(e);
    const ui_app_layout_t next = (ui_app_layout() == UI_APP_LAYOUT_GRID)
                                     ? UI_APP_LAYOUT_LIST
                                     : UI_APP_LAYOUT_GRID;
    page_app_list_set_layout(next);
    lv_obj_t *val = lv_obj_get_child(row, 1);
    if (val != NULL) {
        lv_label_set_text(val, next == UI_APP_LAYOUT_GRID ? "网格" : "列表");
    }
    ui_toast_show(next == UI_APP_LAYOUT_GRID ? "应用列表：网格"
                                             : "应用列表：列表");
}

static void settings_build(ui_page_t *page, void *arg)
{
    (void)arg;
    lv_obj_t *parent = ui_page_content(page);

    lv_obj_t *title = ui_label(parent, "设置", ui_font_title(), UI_COLOR_TEXT);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 20);

    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(list, 428, 4 * UI_ROW_H + 3 * 10);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, 70);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_radius(list, 0, 0);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(list, 10, 0);

    settings_row(list, "显示与亮度", "自动");
    settings_row(list, "无线与连接", "WiFi / 蓝牙");

    lv_obj_t *layout_row = ui_row(list, layout_row_cb);
    ui_label(layout_row, "应用列表布局", ui_font_body(), UI_COLOR_TEXT);
    ui_label(layout_row,
             ui_app_layout() == UI_APP_LAYOUT_GRID ? "网格" : "列表",
             ui_font_caption(), UI_COLOR_TEXT_2);

    settings_row(list, "关于本机", "SakuraPod");
}

const ui_page_desc_t app_settings_page_desc = {
    .id = "settings",
    .title = "设置",
    .build = settings_build,
};
