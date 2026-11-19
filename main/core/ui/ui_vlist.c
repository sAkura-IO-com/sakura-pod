/**
 * @file ui_vlist.c
 * @brief 窗口化滚动列表实现
 */
#include "core/ui/ui_vlist.h"

#include "core/ui/ui_font.h"
#include "core/ui/ui_gesture.h"
#include "core/ui/ui_theme.h"

#include <stdlib.h>
#include <string.h>

struct ui_vlist {
    lv_obj_t *viewport;
    lv_obj_t *content;
    lv_obj_t **rows;
    uint32_t pool;
    uint32_t count;
    int32_t row_h;
    uint32_t first;
    ui_vlist_bind_cb_t bind;
    ui_vlist_click_cb_t click;
    void *ctx;
    const lv_font_t *text_font;
};

static void row_click_cb(lv_event_t *e)
{
    ui_vlist_t *v = lv_event_get_user_data(e);
    if (v == NULL || v->click == NULL) {
        return;
    }
    lv_obj_t *row = (lv_obj_t *)lv_event_get_target(e);
    const int32_t off = (v->row_h - UI_MENU_ROW_H) / 2;
    const int32_t idx = (lv_obj_get_y(row) - off) / v->row_h;
    if (idx >= 0 && (uint32_t)idx < v->count) {
        v->click((uint32_t)idx, v->ctx);
    }
}

static void vlist_delete_cb(lv_event_t *e)
{
    ui_vlist_t *v = lv_event_get_user_data(e);
    if (v == NULL) {
        return;
    }
    free(v->rows);
    free(v);
}

static lv_obj_t *row_create(ui_vlist_t *v)
{
    lv_obj_t *row = lv_obj_create(v->content);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(row, LV_PCT(100), UI_MENU_ROW_H);
    lv_obj_set_style_bg_color(row, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(row, lv_color_hex(UI_COLOR_SURFACE_2),
                              LV_STATE_PRESSED);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_radius(row, 20, 0);
    lv_obj_set_style_pad_left(row, 16, 0);
    lv_obj_set_style_pad_right(row, 16, 0);
    lv_obj_set_style_pad_column(row, 12, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *left = lv_label_create(row);
    lv_obj_set_style_text_font(left,
                               v->text_font != NULL ? v->text_font
                                                    : ui_font_body(),
                               0);
    lv_obj_set_style_text_color(left, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_label_set_long_mode(left, LV_LABEL_LONG_CLIP);
    lv_obj_set_flex_grow(left, 1);

    lv_obj_t *right = lv_label_create(row);
    lv_obj_set_style_text_font(right,
                               v->text_font != NULL ? v->text_font
                                                    : ui_font_caption(),
                               0);
    lv_obj_set_style_text_color(right, lv_color_hex(UI_COLOR_TEXT_2), 0);
    lv_label_set_long_mode(right, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(right, LV_SIZE_CONTENT);

    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row, row_click_cb, LV_EVENT_CLICKED, v);
    return row;
}

static void rebind(ui_vlist_t *v)
{
    for (uint32_t i = 0; i < v->pool; i++) {
        lv_obj_t *row = v->rows[i];
        const uint32_t idx = v->first + i;
        if (idx >= v->count) {
            lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_clear_flag(row, LV_OBJ_FLAG_HIDDEN);
        const int32_t off = (v->row_h - UI_MENU_ROW_H) / 2;
        lv_obj_set_pos(row, 0, (int32_t)idx * v->row_h + off);
        if (v->bind != NULL) {
            v->bind(row, idx, v->ctx);
        }
    }
}

static void scroll_cb(lv_event_t *e)
{
    ui_vlist_t *v = lv_event_get_user_data(e);
    if (v == NULL || v->count == 0) {
        return;
    }
    int32_t y = lv_obj_get_scroll_y(v->viewport);
    uint32_t first = (y > 0) ? (uint32_t)y / (uint32_t)v->row_h : 0;
    if (first + v->pool > v->count) {
        first = (v->count > v->pool) ? v->count - v->pool : 0;
    }
    if (first != v->first) {
        v->first = first;
        rebind(v);
    }
}

ui_vlist_t *ui_vlist_create(lv_obj_t *parent, int32_t w, int32_t h,
                            int32_t row_h, uint32_t count,
                            ui_vlist_bind_cb_t bind,
                            ui_vlist_click_cb_t click, void *ctx)
{
    if (parent == NULL || row_h <= 0) {
        return NULL;
    }
    ui_vlist_t *v = calloc(1, sizeof(*v));
    if (v == NULL) {
        return NULL;
    }
    v->row_h = row_h;
    v->bind = bind;
    v->click = click;
    v->ctx = ctx;
    v->count = count;

    v->viewport = lv_obj_create(parent);
    lv_obj_set_size(v->viewport, w, h);
    lv_obj_set_pos(v->viewport, 0, 0);
    lv_obj_set_style_bg_opa(v->viewport, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(v->viewport, 0, 0);
    lv_obj_set_style_radius(v->viewport, 0, 0);
    lv_obj_set_style_pad_all(v->viewport, 0, 0);
    lv_obj_set_scroll_dir(v->viewport, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(v->viewport, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(v->viewport, lv_color_hex(0x333333),
                              LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(v->viewport, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(v->viewport, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(v->viewport, 2, LV_PART_SCROLLBAR);

    v->content = lv_obj_create(v->viewport);
    lv_obj_remove_flag(v->content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_width(v->content, LV_PCT(100));
    lv_obj_set_height(v->content, h);
    lv_obj_set_style_bg_opa(v->content, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(v->content, 0, 0);
    lv_obj_set_style_radius(v->content, 0, 0);
    lv_obj_set_style_pad_all(v->content, 0, 0);

    v->pool = (uint32_t)(h / row_h) + 2;
    v->rows = calloc(v->pool, sizeof(lv_obj_t *));
    if (v->rows == NULL) {
        free(v);
        return NULL;
    }
    for (uint32_t i = 0; i < v->pool; i++) {
        v->rows[i] = row_create(v);
    }

    lv_obj_add_event_cb(v->viewport, scroll_cb, LV_EVENT_SCROLL, v);
    lv_obj_add_event_cb(v->viewport, vlist_delete_cb, LV_EVENT_DELETE, v);
    ui_vlist_set_count(v, count);
    return v;
}

void ui_vlist_set_count(ui_vlist_t *v, uint32_t count)
{
    if (v == NULL) {
        return;
    }
    v->count = count;
    v->first = 0;
    lv_obj_update_layout(v->content);
    const int32_t vh = lv_obj_get_height(v->viewport);
    int32_t ch = (int32_t)count * v->row_h;
    if (ch < vh) {
        ch = vh;
    }
    lv_obj_set_height(v->content, ch);
    lv_obj_scroll_to_y(v->viewport, 0, LV_ANIM_OFF);
    rebind(v);
}

void ui_vlist_refresh(ui_vlist_t *v)
{
    if (v != NULL) {
        rebind(v);
    }
}

void ui_vlist_scroll_to(ui_vlist_t *v, uint32_t index, bool anim)
{
    if (v == NULL || v->count == 0) {
        return;
    }
    if (index >= v->count) {
        index = v->count - 1;
    }
    lv_obj_scroll_to_y(v->viewport, (int32_t)index * v->row_h,
                       anim ? LV_ANIM_ON : LV_ANIM_OFF);
}

void ui_vlist_set_text(lv_obj_t *row, const char *left, const char *right)
{
    if (row == NULL) {
        return;
    }
    lv_obj_t *l = lv_obj_get_child(row, 0);
    lv_obj_t *r = lv_obj_get_child(row, 1);
    if (l != NULL && left != NULL) {
        lv_label_set_text(l, left);
    }
    if (r != NULL) {
        lv_label_set_text(r, (right != NULL) ? right : "");
    }
}

void ui_vlist_set_text_font(ui_vlist_t *v, const lv_font_t *font)
{
    if (v == NULL) {
        return;
    }
    v->text_font = font;
    for (uint32_t i = 0; i < v->pool; i++) {
        lv_obj_t *row = v->rows[i];
        lv_obj_t *l = lv_obj_get_child(row, 0);
        lv_obj_t *r = lv_obj_get_child(row, 1);
        if (l != NULL) {
            lv_obj_set_style_text_font(l, font != NULL ? font : ui_font_body(), 0);
        }
        if (r != NULL) {
            lv_obj_set_style_text_font(r, font != NULL ? font : ui_font_caption(), 0);
        }
    }
}
