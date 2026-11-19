/**
 * @file app_about.c
 * @brief 关于：版本与字体信息
 */
#include "core/ui/apps/app_about.h"

#include "core/ui/ui_font.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"

static void about_build(ui_page_t *page, void *arg)
{
    (void)arg;
    lv_obj_t *parent = ui_page_content(page);

    lv_obj_t *title = ui_label(parent, "关于", ui_font_title(), UI_COLOR_TEXT);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 20);

    lv_obj_t *card = ui_card(parent, 380, 260);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 10);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(card, 10, 0);

    ui_label(card, "SakuraPod", ui_font_title(), UI_COLOR_TEXT);
    ui_label_wrap(card,
                  "ESP32-S31 · 460×460 AMOLED\n"
                  "LVGL 9.5 · 2bpp 位图字体\n"
                  "UI Framework v1.0",
                  ui_font_body(), UI_COLOR_TEXT_2, 320);
}

const ui_page_desc_t app_about_page_desc = {
    .id = "about",
    .title = "关于",
    .build = about_build,
};
