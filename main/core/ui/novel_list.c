/**
 * @file novel_list.c
 */
#include "core/ui/novel_list.h"

#include <stdlib.h>

#include "core/ui/ui_font.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"

#define COVER_W 56
#define COVER_H 74

struct novel_list {
    lv_obj_t *scroll;
    lv_obj_t *content;
    int32_t w;
    int32_t h;
    int32_t row_h;
    int32_t pool;
    lv_obj_t **rows;
    lv_obj_t **covers;
    lv_obj_t **titles;
    lv_obj_t **subs;
    int32_t *bound;
    uint32_t count;
    novel_list_bind_cb_t bind;
    novel_list_click_cb_t click;
    void *ctx;
};

static novel_list_t *s_active;

static void rebind(novel_list_t *v)
{
    int32_t first = lv_obj_get_scroll_y(v->scroll) / v->row_h;
    if (first < 0) {
        first = 0;
    }
    for (int32_t slot = 0; slot < v->pool; slot++) {
        uint32_t idx = (uint32_t)(first + slot);
        lv_obj_t *row = v->rows[slot];
        if (idx < v->count) {
            bool changed = (v->bound[slot] != (int32_t)idx);
            lv_obj_set_pos(row, 0, (int32_t)idx * v->row_h);
            lv_obj_remove_flag(row, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_user_data(row, (void *)(uintptr_t)idx);
            if (changed) {
                /* 回收行换书时先清掉旧封面，避免“第一本封面串到新书” */
                lv_image_set_src(v->covers[slot], NULL);
                v->bound[slot] = (int32_t)idx;
                if (v->bind != NULL) {
                    v->bind(row, idx, v->ctx);
                }
            }
        } else {
            v->bound[slot] = -1;
            lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void scroll_cb(lv_event_t *e)
{
    novel_list_t *v = (novel_list_t *)lv_event_get_user_data(e);
    if (v != NULL) {
        rebind(v);
    }
}

static void row_click_cb(lv_event_t *e)
{
    lv_obj_t *row = (lv_obj_t *)lv_event_get_target(e);
    novel_list_t *v = s_active;
    if (v == NULL || v->click == NULL) {
        return;
    }
    uint32_t idx = (uint32_t)(uintptr_t)lv_obj_get_user_data(row);
    v->click(idx, v->ctx);
}

novel_list_t *novel_list_create(lv_obj_t *parent, int32_t w, int32_t h,
                                int32_t row_h, uint32_t count,
                                novel_list_bind_cb_t bind,
                                novel_list_click_cb_t click, void *ctx)
{
    novel_list_t *v = (novel_list_t *)calloc(1, sizeof(*v));
    if (v == NULL) {
        return NULL;
    }
    v->w = w;
    v->h = h;
    v->row_h = row_h;
    v->bind = bind;
    v->click = click;
    v->ctx = ctx;
    v->count = count;
    v->pool = h / row_h + 2;

    v->scroll = lv_obj_create(parent);
    lv_obj_set_size(v->scroll, w, h);
    lv_obj_set_style_bg_opa(v->scroll, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(v->scroll, 0, 0);
    lv_obj_set_style_pad_all(v->scroll, 0, 0);
    lv_obj_set_scroll_dir(v->scroll, LV_DIR_VER);
    lv_obj_remove_flag(v->scroll, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_add_event_cb(v->scroll, scroll_cb, LV_EVENT_SCROLL, v);

    v->content = lv_obj_create(v->scroll);
    lv_obj_set_width(v->content, w);
    lv_obj_set_height(v->content, (int32_t)count * row_h);
    lv_obj_set_pos(v->content, 0, 0);
    lv_obj_set_style_bg_opa(v->content, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(v->content, 0, 0);
    lv_obj_set_style_pad_all(v->content, 0, 0);
    lv_obj_remove_flag(v->content, LV_OBJ_FLAG_SCROLLABLE);

    v->rows = (lv_obj_t **)calloc((size_t)v->pool, sizeof(lv_obj_t *));
    v->covers = (lv_obj_t **)calloc((size_t)v->pool, sizeof(lv_obj_t *));
    v->titles = (lv_obj_t **)calloc((size_t)v->pool, sizeof(lv_obj_t *));
    v->subs = (lv_obj_t **)calloc((size_t)v->pool, sizeof(lv_obj_t *));
    v->bound = (int32_t *)calloc((size_t)v->pool, sizeof(int32_t));
    for (int32_t i = 0; i < v->pool; i++) {
        v->bound[i] = -1;
    }

    for (int32_t i = 0; i < v->pool; i++) {
        lv_obj_t *row = lv_obj_create(v->content);
        lv_obj_set_size(row, w, row_h);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *cover_box = lv_obj_create(row);
        lv_obj_set_size(cover_box, COVER_W, COVER_H);
        lv_obj_set_pos(cover_box, 8, (row_h - COVER_H) / 2);
        lv_obj_set_style_bg_color(cover_box, lv_color_hex(UI_COLOR_SURFACE_2), 0);
        lv_obj_set_style_bg_opa(cover_box, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(cover_box, 0, 0);
        lv_obj_set_style_radius(cover_box, 8, 0);
        lv_obj_set_style_pad_all(cover_box, 0, 0);
        lv_obj_set_style_clip_corner(cover_box, true, 0);
        lv_obj_remove_flag(cover_box, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(cover_box, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *cover = lv_image_create(cover_box);
        lv_obj_set_size(cover, COVER_W, COVER_H);
        lv_obj_set_pos(cover, 0, 0);

        lv_obj_t *title = lv_label_create(row);
        lv_obj_set_pos(title, COVER_W + 20, 16);
        lv_obj_set_width(title, w - COVER_W - 28);
        lv_obj_set_style_text_font(title, ui_font_novel(), 0);
        lv_obj_set_style_text_color(title, lv_color_hex(UI_COLOR_TEXT), 0);
        lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);

        lv_obj_t *sub = lv_label_create(row);
        lv_obj_set_pos(sub, COVER_W + 20, 50);
        lv_obj_set_width(sub, w - COVER_W - 28);
        lv_obj_set_style_text_font(sub, ui_font_novel(), 0);
        lv_obj_set_style_text_color(sub, lv_color_hex(UI_COLOR_TEXT_3), 0);
        lv_label_set_long_mode(sub, LV_LABEL_LONG_DOT);

        ui_clickable_bind(row, row_click_cb);

        v->rows[i] = row;
        v->covers[i] = cover;
        v->titles[i] = title;
        v->subs[i] = sub;
    }

    s_active = v;
    rebind(v);
    return v;
}

void novel_list_set_count(novel_list_t *v, uint32_t count)
{
    if (v == NULL) {
        return;
    }
    v->count = count;
    lv_obj_set_height(v->content, (int32_t)count * v->row_h);
    novel_list_refresh(v);
}

void novel_list_refresh(novel_list_t *v)
{
    if (v != NULL) {
        rebind(v);
    }
}

lv_obj_t *novel_list_row_cover(lv_obj_t *row)
{
    if (row == NULL || s_active == NULL) {
        return NULL;
    }
    for (int32_t i = 0; i < s_active->pool; i++) {
        if (s_active->rows[i] == row) {
            return s_active->covers[i];
        }
    }
    return NULL;
}

lv_obj_t *novel_list_row_title(lv_obj_t *row)
{
    if (row == NULL || s_active == NULL) {
        return NULL;
    }
    for (int32_t i = 0; i < s_active->pool; i++) {
        if (s_active->rows[i] == row) {
            return s_active->titles[i];
        }
    }
    return NULL;
}

lv_obj_t *novel_list_row_sub(lv_obj_t *row)
{
    if (row == NULL || s_active == NULL) {
        return NULL;
    }
    for (int32_t i = 0; i < s_active->pool; i++) {
        if (s_active->rows[i] == row) {
            return s_active->subs[i];
        }
    }
    return NULL;
}
