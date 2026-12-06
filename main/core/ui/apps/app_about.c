/**
 * @file app_about.c
 * @brief 关于本机
 */
#include "core/ui/apps/app_about.h"

#include "core/ui/ui_font.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"

static void about_build(ui_page_t *page, void *arg)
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

    ui_config_row(list, "设备", "SakuraPod", NULL);
    ui_config_row(list, "硬件", "ESP32-S31 · 460×460 AMOLED", NULL);
    ui_config_row(list, "音频", "CS43131 · I2S1", NULL);
    ui_config_row(list, "电源", "AXP2101 · 4.2V 锂电", NULL);
    ui_config_row(list, "UI", "统一底座 v1.1", NULL);
    ui_config_row(list, "字体", "2bpp 位图 + 曲库烘焙/TinyTTF 回退", NULL);
}

const ui_page_desc_t app_about_page_desc = {
    .id = "about",
    .title = "关于本机",
    .build = about_build,
};
