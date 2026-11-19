/**
 * @file ui_theme.c
 * @brief 主题初始化与共享样式
 *
 * 默认主题直接初始化成暗色 + 强调色 + 正文字体，stock 控件（slider/switch/
 * arc 等）不用逐个调样式就接近设计语言；页面只需要套 card/tile/row 三个
 * 共享 style。
 */
#include "core/ui/ui_theme.h"

#include "core/ui/ui_font.h"

#include <stdbool.h>

#include "esp_log.h"

static const char *TAG = "ui_theme";

static lv_style_t s_scr;
static lv_style_t s_card;
static lv_style_t s_tile;
static lv_style_t s_tile_pressed;
static lv_style_t s_row;
static lv_style_t s_text_primary;
static lv_style_t s_text_secondary;
static bool s_inited = false;

lv_style_t *ui_style_screen(void) { return &s_scr; }
lv_style_t *ui_style_card(void) { return &s_card; }
lv_style_t *ui_style_tile(void) { return &s_tile; }
lv_style_t *ui_style_tile_pressed(void) { return &s_tile_pressed; }
lv_style_t *ui_style_row(void) { return &s_row; }
lv_style_t *ui_style_text_primary(void) { return &s_text_primary; }
lv_style_t *ui_style_text_secondary(void) { return &s_text_secondary; }

static void style_flat(lv_style_t *style)
{
    lv_style_set_border_width(style, 0);
    lv_style_set_outline_width(style, 0);
    lv_style_set_shadow_width(style, 0);
}

void ui_theme_init(lv_display_t *disp)
{
    if (s_inited) {
        return;
    }
    s_inited = true;

    /* 暗色默认主题：强调色/成功色 + 正文字体，stock 控件直接可用 */
    lv_theme_t *theme = lv_theme_default_init(
        disp, lv_color_hex(UI_COLOR_ACCENT), lv_color_hex(UI_COLOR_SUCCESS),
        true, ui_font_body());
    if (theme != NULL) {
        lv_display_set_theme(disp, theme);
    } else {
        ESP_LOGW(TAG, "default theme init failed");
    }

    /* 屏幕：纯黑、无内边距（否则壳/分页会偏移） */
    lv_style_init(&s_scr);
    lv_style_set_bg_color(&s_scr, lv_color_hex(UI_COLOR_BG));
    lv_style_set_bg_opa(&s_scr, LV_OPA_COVER);
    lv_style_set_radius(&s_scr, 0);
    lv_style_set_pad_all(&s_scr, 0);
    style_flat(&s_scr);

    /* 卡片：深灰面 + 大圆角 + 20 内边距 */
    lv_style_init(&s_card);
    lv_style_set_bg_color(&s_card, lv_color_hex(UI_COLOR_SURFACE));
    lv_style_set_bg_opa(&s_card, LV_OPA_COVER);
    lv_style_set_radius(&s_card, UI_RADIUS_CARD);
    lv_style_set_pad_all(&s_card, UI_SPACE_L);
    style_flat(&s_card);

    /* 瓷砖：可点击卡片 */
    lv_style_init(&s_tile);
    lv_style_set_bg_color(&s_tile, lv_color_hex(UI_COLOR_SURFACE));
    lv_style_set_bg_opa(&s_tile, LV_OPA_COVER);
    lv_style_set_radius(&s_tile, UI_RADIUS_TILE);
    lv_style_set_pad_all(&s_tile, UI_SPACE_M);
    style_flat(&s_tile);

    lv_style_init(&s_tile_pressed);
    lv_style_set_bg_color(&s_tile_pressed, lv_color_hex(UI_COLOR_SURFACE_2));

    /* 列表行：透明底、左右 20、无圆角 */
    lv_style_init(&s_row);
    lv_style_set_bg_color(&s_row, lv_color_hex(UI_COLOR_SURFACE));
    lv_style_set_bg_opa(&s_row, LV_OPA_COVER);
    lv_style_set_radius(&s_row, UI_SPACE_M);
    lv_style_set_pad_hor(&s_row, UI_SPACE_L);
    lv_style_set_pad_ver(&s_row, UI_SPACE_S);
    style_flat(&s_row);

    /* 文本 */
    lv_style_init(&s_text_primary);
    lv_style_set_text_color(&s_text_primary, lv_color_hex(UI_COLOR_TEXT));
    lv_style_set_text_font(&s_text_primary, ui_font_body());

    lv_style_init(&s_text_secondary);
    lv_style_set_text_color(&s_text_secondary, lv_color_hex(UI_COLOR_TEXT_2));
    lv_style_set_text_font(&s_text_secondary, ui_font_body());

    ESP_LOGI(TAG, "theme ready (accent #%06X, bg #%06X)", UI_COLOR_ACCENT,
             UI_COLOR_BG);
}
