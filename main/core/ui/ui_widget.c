/**
 * @file ui_widget.c
 * @brief 组件工厂实现
 *
 * 所有尺寸/颜色都来自 ui_theme 的 token 与共享 style；这里只负责把 LVGL
 * 原生控件组合成"手表可用"的形态（大圆角、大触摸目标、文本自适应）。
 */
#include "core/ui/ui_widget.h"

#include "core/ui/ui_font.h"
#include "core/ui/ui_gesture.h"
#include "core/ui/ui_theme.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static void widget_obj_flat(lv_obj_t *obj)
{
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_outline_width(obj, 0, 0);
}

typedef union {
    lv_event_cb_t cb;
    void *ptr;
} click_cb_box_t;

static lv_event_cb_t event_user_cb(lv_event_t *e)
{
    click_cb_box_t box;
    box.ptr = lv_event_get_user_data(e);
    return box.cb;
}

static void clickable_dispatch(lv_event_t *e)
{
    if (lv_event_get_target(e) != lv_event_get_current_target(e)) return;
    if (!ui_gesture_click_allowed(e)) return;
    lv_event_cb_t cb = event_user_cb(e);
    if (cb != NULL) cb(e);
}

static struct {
    lv_obj_t *obj;
    int32_t origin;
    bool pressed;
    bool blocked;
    bool restoring;
} s_value_guard;

static void slider_guard_pressed(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target(e);
    s_value_guard.obj = slider;
    s_value_guard.origin = lv_slider_get_value(slider);
    s_value_guard.pressed = true;
    s_value_guard.blocked = false;
    s_value_guard.restoring = false;
}

static void slider_guard_changed(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target(e);
    if (s_value_guard.obj != slider || s_value_guard.restoring) return;

    if (ui_gesture_is_vertical_motion()) {
        const bool first = !s_value_guard.blocked;
        s_value_guard.blocked = true;
        if (lv_slider_get_value(slider) != s_value_guard.origin) {
            s_value_guard.restoring = true;
            lv_slider_set_value(slider, s_value_guard.origin, LV_ANIM_OFF);
            s_value_guard.restoring = false;
        }
        if (first) {
            lv_event_cb_t cb = event_user_cb(e);
            if (cb != NULL) cb(e);
        }
        return;
    }
    lv_event_cb_t cb = event_user_cb(e);
    if (cb != NULL) cb(e);
}

static void switch_guard_pressed(lv_event_t *e)
{
    lv_obj_t *sw = lv_event_get_target(e);
    s_value_guard.obj = sw;
    s_value_guard.origin = lv_obj_has_state(sw, LV_STATE_CHECKED) ? 1 : 0;
    s_value_guard.pressed = true;
    s_value_guard.blocked = false;
    s_value_guard.restoring = false;
}

static void value_guard_deleted(lv_event_t *e)
{
    if (s_value_guard.obj == lv_event_get_target(e)) {
        s_value_guard.obj = NULL;
        s_value_guard.origin = 0;
        s_value_guard.pressed = false;
        s_value_guard.blocked = false;
        s_value_guard.restoring = false;
    }
}

static void switch_guard_changed(lv_event_t *e)
{
    lv_obj_t *sw = lv_event_get_target(e);
    if (s_value_guard.obj != sw || s_value_guard.restoring) return;

    if (s_value_guard.pressed && !ui_gesture_click_allowed_now()) {
        s_value_guard.restoring = true;
        if (s_value_guard.origin) {
            lv_obj_add_state(sw, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(sw, LV_STATE_CHECKED);
        }
        s_value_guard.restoring = false;
        s_value_guard.pressed = false;
        return;
    }
    lv_event_cb_t cb = event_user_cb(e);
    s_value_guard.pressed = false;
    if (cb != NULL) cb(e);
}

void ui_clickable_bind(lv_obj_t *obj, lv_event_cb_t cb)
{
    if (obj == NULL || cb == NULL) return;
    lv_obj_add_flag(obj, LV_OBJ_FLAG_EVENT_BUBBLE);
    click_cb_box_t box = { .cb = cb };
    lv_obj_add_event_cb(obj, clickable_dispatch, LV_EVENT_CLICKED, box.ptr);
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
    /* 背景只用黑/灰；图标本身允许彩色，但不用渐变 */
    lv_obj_set_style_bg_color(icon, lv_color_hex(color_a), 0);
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
        ui_clickable_bind(obj, cb);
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
        ui_clickable_bind(obj, cb);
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
        ui_clickable_bind(btn, cb);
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
        click_cb_box_t box = { .cb = cb };
        lv_obj_add_event_cb(slider, slider_guard_pressed, LV_EVENT_PRESSED, NULL);
        lv_obj_add_event_cb(slider, slider_guard_changed, LV_EVENT_VALUE_CHANGED,
                            box.ptr);
        lv_obj_add_event_cb(slider, value_guard_deleted, LV_EVENT_DELETE, NULL);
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
        click_cb_box_t box = { .cb = cb };
        lv_obj_add_event_cb(sw, switch_guard_pressed, LV_EVENT_PRESSED, NULL);
        lv_obj_add_event_cb(sw, switch_guard_changed, LV_EVENT_VALUE_CHANGED,
                            box.ptr);
        lv_obj_add_event_cb(sw, value_guard_deleted, LV_EVENT_DELETE, NULL);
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


/* ------------------------------------------------------------------ */
/* 统一菜单 / 配置行                                                   */
/* ------------------------------------------------------------------ */

static void row_base(lv_obj_t *row, int32_t h)
{
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_height(row, h);
    lv_obj_set_style_bg_color(row, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(row, lv_color_hex(UI_COLOR_SURFACE_2),
                              LV_STATE_PRESSED);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_radius(row, 24, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
}

lv_obj_t *ui_menu_row(lv_obj_t *parent, const char *icon,
                      uint32_t color_a, uint32_t color_b,
                      const char *title, lv_event_cb_t on_click)
{
    lv_obj_t *row = lv_obj_create(parent);
    row_base(row, UI_MENU_ROW_H);
    lv_obj_set_style_pad_left(row, 16, 0);
    lv_obj_set_style_pad_right(row, 16, 0);
    lv_obj_set_style_pad_column(row, 16, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    ui_icon_circle(row, icon, 56, color_a, color_b, ui_font_title());

    lv_obj_t *label = ui_label(row, title, ui_font_row_title(), UI_COLOR_TEXT);
    lv_obj_set_flex_grow(label, 1);
    lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);

    ui_label(row, LV_SYMBOL_RIGHT, ui_font_caption(), UI_COLOR_TEXT_3);

    if (on_click != NULL) {
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        ui_clickable_bind(row, on_click);
    }
    return row;
}

lv_obj_t *ui_config_row(lv_obj_t *parent, const char *title,
                        const char *value, lv_event_cb_t on_click)
{
    lv_obj_t *row = lv_obj_create(parent);
    row_base(row, UI_MENU_ROW_H);
    lv_obj_set_style_pad_left(row, 20, 0);
    lv_obj_set_style_pad_right(row, 20, 0);
    lv_obj_set_style_pad_top(row, 10, 0);
    lv_obj_set_style_pad_bottom(row, 10, 0);
    lv_obj_set_style_pad_row(row, 2, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);

    lv_obj_t *t = ui_label(row, title, ui_font_row_title(), UI_COLOR_TEXT);
    lv_obj_set_width(t, LV_PCT(100));
    lv_label_set_long_mode(t, LV_LABEL_LONG_CLIP);
    lv_obj_t *v = ui_label(row, value != NULL ? value : "",
                           ui_font_caption(), UI_COLOR_TEXT_2);
    lv_obj_set_width(v, LV_PCT(100));
    lv_label_set_long_mode(v, LV_LABEL_LONG_CLIP);

    if (on_click != NULL) {
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        ui_clickable_bind(row, on_click);
    }
    return row;
}

lv_obj_t *ui_toggle_row(lv_obj_t *parent, const char *title,
                        const char *value, bool on,
                        lv_event_cb_t on_click, lv_obj_t **out_switch)
{
    lv_obj_t *row = lv_obj_create(parent);
    row_base(row, UI_MENU_ROW_H);
    lv_obj_set_style_pad_left(row, 20, 0);
    lv_obj_set_style_pad_right(row, 20, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *left = lv_obj_create(row);
    lv_obj_remove_flag(left, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(left, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(left, 300, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(left, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(left, 0, 0);
    lv_obj_set_style_pad_all(left, 0, 0);
    lv_obj_set_style_pad_row(left, 2, 0);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);

    lv_obj_t *t = ui_label(left, title, ui_font_row_title(), UI_COLOR_TEXT);
    lv_obj_set_width(t, LV_PCT(100));
    lv_label_set_long_mode(t, LV_LABEL_LONG_CLIP);
    lv_obj_t *v = ui_label(left, value != NULL ? value : "",
                           ui_font_caption(), UI_COLOR_TEXT_2);
    lv_obj_set_width(v, LV_PCT(100));
    lv_label_set_long_mode(v, LV_LABEL_LONG_CLIP);

    lv_obj_t *sw = lv_switch_create(row);
    lv_obj_set_size(sw, 84, 48);
    lv_obj_remove_flag(sw, LV_OBJ_FLAG_CLICKABLE);
    if (on) {
        lv_obj_add_state(sw, LV_STATE_CHECKED);
    }
    if (out_switch != NULL) {
        *out_switch = sw;
    }

    if (on_click != NULL) {
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        ui_clickable_bind(row, on_click);
    }
    return row;
}

void ui_toggle_row_set(lv_obj_t *sw, bool on)
{
    if (sw == NULL) {
        return;
    }
    if (on) {
        lv_obj_add_state(sw, LV_STATE_CHECKED);
    } else {
        lv_obj_remove_state(sw, LV_STATE_CHECKED);
    }
}

void ui_config_row_set_value(lv_obj_t *row, const char *value)
{
    if (row == NULL) {
        return;
    }
    const char *txt = value != NULL ? value : "";
    const uint32_t n = lv_obj_get_child_count(row);
    if (n == 0) {
        return;
    }
    lv_obj_t *last = lv_obj_get_child(row, (int32_t)n - 1);
    if (lv_obj_check_type(last, &lv_switch_class)) {
        if (n < 2) {
            return;
        }
        lv_obj_t *left = lv_obj_get_child(row, 0);
        if (left != NULL) {
            lv_obj_t *v = lv_obj_get_child(left, 1);
            if (v != NULL && strcmp(lv_label_get_text(v), txt) != 0) {
                lv_label_set_text(v, txt);
            }
        }
        return;
    }
    if (strcmp(lv_label_get_text(last), txt) != 0) {
        lv_label_set_text(last, txt);
    }
}

lv_obj_t *ui_section_label(lv_obj_t *parent, const char *text)
{
    lv_obj_t *l = ui_label(parent, text, ui_font_caption(), UI_COLOR_TEXT_2);
    lv_obj_set_width(l, LV_PCT(100));
    lv_obj_set_style_pad_left(l, 4, 0);
    return l;
}


lv_obj_t *ui_list_row(lv_obj_t *parent, const char *left, const char *right,
                      lv_event_cb_t on_click)
{
    lv_obj_t *row = lv_obj_create(parent);
    row_base(row, UI_MENU_ROW_H);
    lv_obj_set_style_radius(row, 24, 0);
    lv_obj_set_style_pad_left(row, 16, 0);
    lv_obj_set_style_pad_right(row, 16, 0);
    lv_obj_set_style_pad_column(row, 12, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *l = ui_label(row, left != NULL ? left : "", ui_font_body(),
                           UI_COLOR_TEXT);
    lv_obj_set_flex_grow(l, 1);
    lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
    lv_obj_t *r = ui_label(row, right != NULL ? right : "", ui_font_caption(),
                           UI_COLOR_TEXT_2);
    lv_obj_set_width(r, LV_SIZE_CONTENT);

    if (on_click != NULL) {
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        ui_clickable_bind(row, on_click);
    }
    return row;
}
