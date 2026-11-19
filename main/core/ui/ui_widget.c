/**
 * @file ui_widget.c
 * @brief 组件工厂实现
 *
 * 所有尺寸/颜色都来自 ui_theme 的 token 与共享 style；这里只负责把 LVGL
 * 原生控件组合成"手表可用"的形态（大圆角、大触摸目标、文本自适应）。
 */
#include "core/ui/ui_widget.h"

#include "core/ui/ui_font.h"
#include "core/ui/ui_theme.h"

#include <stdbool.h>
#include <stdint.h>

static void widget_obj_flat(lv_obj_t *obj)
{
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_outline_width(obj, 0, 0);
}

static lv_obj_t *label_create(lv_obj_t *parent, const char *text,
                              const lv_font_t *font, uint32_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_style_text_line_space(label, 6, 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, 0);
    return label;
}

lv_obj_t *ui_label(lv_obj_t *parent, const char *text, const lv_font_t *font,
                   uint32_t color)
{
    lv_obj_t *label = label_create(parent, text, font, color);
    lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(label, LV_SIZE_CONTENT);
    return label;
}

lv_obj_t *ui_label_wrap(lv_obj_t *parent, const char *text, const lv_font_t *font,
                        uint32_t color, int32_t width)
{
    lv_obj_t *label = label_create(parent, text, font, color);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(label, width);
    lv_obj_set_height(label, LV_SIZE_CONTENT);
    return label;
}

lv_obj_t *ui_label_marquee(lv_obj_t *parent, const char *text,
                           const lv_font_t *font, uint32_t color, int32_t width)
{
    lv_obj_t *label = label_create(parent, text, font, color);
    lv_label_set_long_mode(label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(label, width);
    return label;
}

lv_obj_t *ui_card(lv_obj_t *parent, int32_t w, int32_t h)
{
    lv_obj_t *obj = lv_obj_create(parent);
    widget_obj_flat(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_style(obj, ui_style_card(), 0);
    lv_obj_set_size(obj, w, h);
    return obj;
}

lv_obj_t *ui_icon_circle(lv_obj_t *parent, const char *symbol, int32_t dia,
                         uint32_t color_a, uint32_t color_b,
                         const lv_font_t *font)
{
    lv_obj_t *icon = lv_obj_create(parent);
    widget_obj_flat(icon);
    lv_obj_remove_flag(icon, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(icon, dia, dia);
    lv_obj_set_style_radius(icon, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(icon, lv_color_hex(color_a), 0);
    lv_obj_set_style_bg_grad_color(icon, lv_color_hex(color_b), 0);
    lv_obj_set_style_bg_grad_dir(icon, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(icon, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(icon, 0, 0);

    lv_obj_t *sym = label_create(icon, symbol, font, UI_COLOR_TEXT);
    lv_obj_center(sym);
    return icon;
}

lv_obj_t *ui_tile(lv_obj_t *parent, int32_t w, int32_t h, lv_event_cb_t cb)
{
    lv_obj_t *obj = lv_obj_create(parent);
    widget_obj_flat(obj);
    lv_obj_add_style(obj, ui_style_tile(), 0);
    lv_obj_add_style(obj, ui_style_tile_pressed(), LV_STATE_PRESSED);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(obj, w, h);
    if (cb != NULL) {
        lv_obj_add_event_cb(obj, cb, LV_EVENT_CLICKED, NULL);
    }
    return obj;
}

lv_obj_t *ui_row(lv_obj_t *parent, lv_event_cb_t cb)
{
    lv_obj_t *obj = lv_obj_create(parent);
    widget_obj_flat(obj);
    lv_obj_add_style(obj, ui_style_row(), 0);
    lv_obj_set_size(obj, LV_PCT(100), UI_ROW_H);
    lv_obj_set_flex_flow(obj, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(obj, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    if (cb != NULL) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(obj, cb, LV_EVENT_CLICKED, NULL);
    } else {
        /* 非交互行不要抢按压，否则首页/覆盖页的拖拽收不到事件 */
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    }
    return obj;
}

lv_obj_t *ui_button(lv_obj_t *parent, const char *text, int32_t w, int32_t h,
                    lv_event_cb_t cb)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_remove_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_radius(btn, UI_RADIUS_BUTTON, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(UI_COLOR_ACCENT), 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    if (cb != NULL) {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    }

    lv_obj_t *label = label_create(btn, text, ui_font_body(), UI_COLOR_TEXT);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(label);
    return btn;
}

lv_obj_t *ui_slider(lv_obj_t *parent, int32_t w, int32_t min, int32_t max,
                    int32_t value, lv_event_cb_t cb)
{
    lv_obj_t *slider = lv_slider_create(parent);
    lv_obj_set_size(slider, w, UI_SLIDER_H);
    lv_obj_set_style_pad_all(slider, 8, LV_PART_KNOB);
    lv_obj_set_style_bg_color(slider, lv_color_hex(UI_COLOR_SURFACE_2), LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(UI_COLOR_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(UI_COLOR_TEXT), LV_PART_KNOB);
    lv_slider_set_range(slider, min, max);
    lv_slider_set_value(slider, value, LV_ANIM_OFF);
    if (cb != NULL) {
        lv_obj_add_event_cb(slider, cb, LV_EVENT_VALUE_CHANGED, NULL);
    }
    return slider;
}

lv_obj_t *ui_switch(lv_obj_t *parent, bool checked, lv_event_cb_t cb)
{
    lv_obj_t *sw = lv_switch_create(parent);
    lv_obj_set_size(sw, UI_SWITCH_W, UI_SWITCH_H);
    if (checked) {
        lv_obj_add_state(sw, LV_STATE_CHECKED);
    }
    if (cb != NULL) {
        lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, NULL);
    }
    return sw;
}

lv_obj_t *ui_dots(lv_obj_t *parent, uint32_t count)
{
    lv_obj_t *box = lv_obj_create(parent);
    widget_obj_flat(box);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(box, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(box, 0, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(box, UI_SPACE_XS, 0);

    for (uint32_t i = 0; i < count; i++) {
        lv_obj_t *dot = lv_obj_create(box);
        widget_obj_flat(dot);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(dot, 8, 8);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hex(UI_COLOR_TEXT_3), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    }
    ui_dots_set(box, 0);
    return box;
}

void ui_dots_set(lv_obj_t *dots, uint32_t active)
{
    /* 滚动事件每帧都会回调；页码没变时直接返回，避免反复给圆点写
       局部样式属性（每次 set_style 都会分配/替换属性，滚动时是纯 churn）。 */
    const uint32_t prev = (uint32_t)(uintptr_t)lv_obj_get_user_data(dots);
    if (prev == active + 1) {
        return;
    }
    lv_obj_set_user_data(dots, (void *)(uintptr_t)(active + 1));

    const uint32_t count = lv_obj_get_child_count(dots);
    for (uint32_t i = 0; i < count; i++) {
        lv_obj_t *dot = lv_obj_get_child(dots, (int32_t)i);
        lv_obj_set_style_bg_color(
            dot, lv_color_hex(i == active ? UI_COLOR_TEXT : UI_COLOR_TEXT_3), 0);
    }
}
