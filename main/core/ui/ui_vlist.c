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
    uint32_t *row_idx;          /* 每行当前绑定的数据下标；稳定重绑用 */
    uint32_t pool;
    uint32_t count;
    int32_t row_h;
    int32_t row_gap;
    uint32_t first;
    ui_vlist_bind_cb_t bind;
    ui_vlist_click_cb_t click;
    void *ctx;
    const lv_font_t *text_font;
    bool marquee_on;
    uint32_t last_scroll_tick;   /* 最近一次滚动事件；用于 300ms 防误触 */
};

#define VLIST_HL_BG   lv_color_hex(0x193A55)
#define VLIST_HL_SUB  lv_color_hex(0xBFD9FF)

static void row_click_cb(lv_event_t *e)
{
    ui_vlist_t *v = lv_event_get_user_data(e);
    if (v == NULL || v->click == NULL ||
        lv_event_get_target(e) != lv_event_get_current_target(e)) {
        return;
    }
    if (!ui_gesture_click_allowed(e)) {
        return;
    }
    /* 滚动防误触：最近 300ms 内发生过滚动就不命中。
       不能用粘滞 bool：程序化 scroll_to 可能只发 SCROLL 不发 SCROLL_END。 */
    if (v->last_scroll_tick != 0 &&
        lv_tick_elaps(v->last_scroll_tick) < 300) {
        return;
    }
    /* 事件可能从文字容器冒泡过来；用行对象当前绑定的数据索引，
       不要从 y 反算（滚动/稳定重绑后位置与绑定索引可能不同步）。 */
    lv_obj_t *row = (lv_obj_t *)lv_event_get_current_target(e);
    uint32_t idx = UINT32_MAX;
    for (uint32_t j = 0; j < v->pool; j++) {
        if (v->rows[j] == row) {
            idx = v->row_idx[j];
            break;
        }
    }
    if (idx < v->count) {
        v->click(idx, v->ctx);
    }
}

static void vlist_delete_cb(lv_event_t *e)
{
    ui_vlist_t *v = lv_event_get_user_data(e);
    if (v == NULL) {
        return;
    }
    free(v->rows);
    free(v->row_idx);
    free(v);
}

static lv_obj_t *row_create(ui_vlist_t *v)
{
    lv_obj_t *row = lv_obj_create(v->content);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    int32_t rh = v->row_h > 0 ? v->row_h : UI_MENU_ROW_H;
    if (v->row_gap > 0 && v->row_gap < rh) rh -= v->row_gap;
    lv_obj_set_size(row, LV_PCT(100), rh);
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

    /* row children: [0]=text column (title/sub), [1]=right label */
    lv_obj_t *col = lv_obj_create(row);
    lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(col, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(col, 0, 0);
    lv_obj_set_style_radius(col, 0, 0);
    lv_obj_set_style_pad_all(col, 0, 0);
    lv_obj_set_style_pad_row(col, 2, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_flex_grow(col, 1);

    lv_obj_t *left = lv_label_create(col);
    lv_obj_set_style_text_font(left,
                               v->text_font != NULL ? v->text_font
                                                    : ui_font_body(),
                               0);
    lv_obj_set_style_text_color(left, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_label_set_long_mode(left,
                           v->marquee_on ? LV_LABEL_LONG_SCROLL_CIRCULAR
                                         : LV_LABEL_LONG_CLIP);
    lv_obj_set_width(left, LV_PCT(100));

    lv_obj_t *sub = lv_label_create(col);
    lv_obj_set_style_text_font(sub,
                               v->text_font != NULL ? ui_font_content_small()
                                                    : ui_font_caption(),
                               0);
    lv_obj_set_style_text_color(sub, lv_color_hex(UI_COLOR_TEXT_2), 0);
    lv_label_set_long_mode(sub, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(sub, LV_PCT(100));
    lv_obj_add_flag(sub, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *right = lv_label_create(row);
    lv_obj_set_style_text_font(right,
                               v->text_font != NULL ? ui_font_content_small()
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
    if (v->pool == 0) return;
    const uint32_t nvis = (v->count > v->first)
                              ? (((v->count - v->first) < v->pool)
                                     ? (v->count - v->first)
                                     : v->pool)
                              : 0;
    int32_t slot[v->pool];
    bool used[v->pool];
    for (uint32_t j = 0; j < v->pool; j++) {
        slot[j] = -1;
        used[j] = false;
    }

    /* 1. 仍然可见的条目：优先保留原来的行对象，marquee 不被打断 */
    for (uint32_t k = 0; k < nvis; k++) {
        const uint32_t idx = v->first + k;
        for (uint32_t j = 0; j < v->pool; j++) {
            if (!used[j] && v->row_idx[j] == idx) {
                slot[k] = (int32_t)j;
                used[j] = true;
                break;
            }
        }
    }
    /* 2. 新进入视口的条目：复用离开视口的行对象 */
    for (uint32_t k = 0; k < nvis; k++) {
        if (slot[k] >= 0) continue;
        for (uint32_t j = 0; j < v->pool; j++) {
            if (!used[j]) {
                slot[k] = (int32_t)j;
                used[j] = true;
                break;
            }
        }
    }

    const int32_t row_h = v->row_h > 0 ? v->row_h : UI_MENU_ROW_H;
    for (uint32_t k = 0; k < nvis; k++) {
        const int32_t j = slot[k];
        if (j < 0) continue;
        const uint32_t idx = v->first + k;
        lv_obj_t *row = v->rows[j];
        lv_obj_clear_flag(row, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(row, 0, (int32_t)idx * row_h);
        if (v->row_idx[j] != idx) {
            v->row_idx[j] = idx;
            if (v->bind != NULL) v->bind(row, idx, v->ctx);
        }
    }
    for (uint32_t j = 0; j < v->pool; j++) {
        if (!used[j]) {
            lv_obj_add_flag(v->rows[j], LV_OBJ_FLAG_HIDDEN);
            v->row_idx[j] = UINT32_MAX;
        }
    }
}

static void clear_pressed_rows(ui_vlist_t *v)
{
    for (uint32_t i = 0; i < v->pool; i++) {
        if (v->rows[i] != NULL &&
            lv_obj_has_state(v->rows[i], LV_STATE_PRESSED)) {
            lv_obj_clear_state(v->rows[i], LV_STATE_PRESSED);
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

static void scroll_begin_cb(lv_event_t *e)
{
    ui_vlist_t *v = lv_event_get_user_data(e);
    if (v != NULL) {
        v->last_scroll_tick = lv_tick_get();
        clear_pressed_rows(v);
    }
}

static void scroll_end_cb(lv_event_t *e)
{
    ui_vlist_t *v = lv_event_get_user_data(e);
    if (v != NULL) v->last_scroll_tick = lv_tick_get();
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
    v->marquee_on = true;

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

    v->pool = (uint32_t)((h + row_h - 1) / row_h) + 2;
    v->rows = calloc(v->pool, sizeof(lv_obj_t *));
    v->row_idx = calloc(v->pool, sizeof(uint32_t));
    if (v->rows == NULL || v->row_idx == NULL) {
        free(v->rows);
        free(v->row_idx);
        free(v);
        return NULL;
    }
    for (uint32_t i = 0; i < v->pool; i++) {
        v->rows[i] = row_create(v);
        v->row_idx[i] = UINT32_MAX;
    }

    lv_obj_add_event_cb(v->viewport, scroll_cb, LV_EVENT_SCROLL, v);
    lv_obj_add_event_cb(v->viewport, scroll_begin_cb, LV_EVENT_SCROLL_BEGIN, v);
    lv_obj_add_event_cb(v->viewport, scroll_end_cb, LV_EVENT_SCROLL_END, v);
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
    v->last_scroll_tick = 0;   /* 页面构建/换数据不算用户滚动 */
    for (uint32_t j = 0; j < v->pool; j++) v->row_idx[j] = UINT32_MAX;
    rebind(v);
}

void ui_vlist_update_count(ui_vlist_t *v, uint32_t count)
{
    if (v == NULL) {
        return;
    }
    v->count = count;
    lv_obj_update_layout(v->viewport);
    const int32_t vh = lv_obj_get_height(v->viewport);
    int32_t ch = (int32_t)count * v->row_h;
    if (ch < vh) {
        ch = vh;
    }
    lv_obj_set_height(v->content, ch);
    int32_t sy = lv_obj_get_scroll_y(v->viewport);
    int32_t max_sy = ch - vh;
    if (max_sy < 0) max_sy = 0;
    if (sy > max_sy) {
        sy = max_sy;
        lv_obj_scroll_to_y(v->viewport, sy, LV_ANIM_OFF);
    }
    uint32_t first = (sy > 0) ? (uint32_t)sy / (uint32_t)v->row_h : 0;
    if (first + v->pool > v->count) {
        first = (v->count > v->pool) ? (v->count - v->pool) : 0;
    }
    v->first = first;
    for (uint32_t j = 0; j < v->pool; j++) v->row_idx[j] = UINT32_MAX;
    rebind(v);
}

void ui_vlist_refresh(ui_vlist_t *v)
{
    if (v != NULL) {
        for (uint32_t j = 0; j < v->pool; j++) v->row_idx[j] = UINT32_MAX;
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
    v->last_scroll_tick = 0;   /* 程序化定位不锁点击 */
}

void ui_vlist_set_text(lv_obj_t *row, const char *title, const char *right)
{
    if (row == NULL) return;
    lv_obj_t *col = lv_obj_get_child(row, 0);
    lv_obj_t *r = lv_obj_get_child(row, 1);
    lv_obj_t *l = (col != NULL) ? lv_obj_get_child(col, 0) : NULL;
    lv_obj_t *sub = (col != NULL) ? lv_obj_get_child(col, 1) : NULL;
    if (l != NULL && title != NULL &&
        strcmp(lv_label_get_text(l), title) != 0) {
        lv_label_set_text(l, title);
    }
    if (sub != NULL) lv_obj_add_flag(sub, LV_OBJ_FLAG_HIDDEN);
    if (r != NULL) {
        const char *rt = (right != NULL) ? right : "";
        if (strcmp(lv_label_get_text(r), rt) != 0) lv_label_set_text(r, rt);
    }
}

void ui_vlist_set_text2(lv_obj_t *row, const char *title, const char *sub,
                        const char *right)
{
    if (row == NULL) return;
    lv_obj_t *col = lv_obj_get_child(row, 0);
    lv_obj_t *r = lv_obj_get_child(row, 1);
    lv_obj_t *l = (col != NULL) ? lv_obj_get_child(col, 0) : NULL;
    lv_obj_t *sb = (col != NULL) ? lv_obj_get_child(col, 1) : NULL;
    if (l != NULL && title != NULL &&
        strcmp(lv_label_get_text(l), title) != 0) {
        lv_label_set_text(l, title);
    }
    if (sb != NULL) {
        if (sub != NULL && sub[0] != '\0') {
            if (strcmp(lv_label_get_text(sb), sub) != 0) {
                lv_label_set_text(sb, sub);
            }
            lv_obj_clear_flag(sb, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(sb, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (r != NULL) {
        const char *rt = (right != NULL) ? right : "";
        if (strcmp(lv_label_get_text(r), rt) != 0) lv_label_set_text(r, rt);
    }
}

void ui_vlist_row_set_highlight(lv_obj_t *row, bool on)
{
    if (row == NULL) return;
    lv_color_t want_bg = on ? VLIST_HL_BG : lv_color_hex(UI_COLOR_SURFACE);
    if (lv_color_eq(lv_obj_get_style_bg_color(row, 0), want_bg)) {
        return;
    }
    lv_obj_set_style_bg_color(row, want_bg, 0);
    lv_obj_t *col = lv_obj_get_child(row, 0);
    lv_obj_t *l = (col != NULL) ? lv_obj_get_child(col, 0) : NULL;
    lv_obj_t *sub = (col != NULL) ? lv_obj_get_child(col, 1) : NULL;
    lv_obj_t *r = lv_obj_get_child(row, 1);
    if (l != NULL) {
        lv_obj_set_style_text_color(l,
                                    on ? lv_color_white()
                                       : lv_color_hex(UI_COLOR_TEXT), 0);
    }
    if (sub != NULL) {
        lv_obj_set_style_text_color(sub,
                                    on ? VLIST_HL_SUB
                                       : lv_color_hex(UI_COLOR_TEXT_2), 0);
    }
    if (r != NULL) {
        lv_obj_set_style_text_color(r,
                                    on ? VLIST_HL_SUB
                                       : lv_color_hex(UI_COLOR_TEXT_2), 0);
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
        lv_obj_t *col = lv_obj_get_child(row, 0);
        lv_obj_t *l = (col != NULL) ? lv_obj_get_child(col, 0) : NULL;
        lv_obj_t *sub = (col != NULL) ? lv_obj_get_child(col, 1) : NULL;
        lv_obj_t *r = lv_obj_get_child(row, 1);
        if (l != NULL) {
            lv_obj_set_style_text_font(l, font != NULL ? font : ui_font_body(), 0);
        }
        if (sub != NULL) {
            lv_obj_set_style_text_font(
                sub, font != NULL ? ui_font_content_small() : ui_font_caption(),
                0);
        }
        if (r != NULL) {
            lv_obj_set_style_text_font(
                r, font != NULL ? ui_font_content_small() : ui_font_caption(), 0);
        }
    }
}

void ui_vlist_set_marquee(ui_vlist_t *v, bool on)
{
    if (v == NULL || v->marquee_on == on) {
        return;
    }
    v->marquee_on = on;
    lv_label_long_mode_t mode = on ? LV_LABEL_LONG_SCROLL_CIRCULAR
                                   : LV_LABEL_LONG_CLIP;
    for (uint32_t i = 0; i < v->pool; i++) {
        lv_obj_t *row = v->rows[i];
        lv_obj_t *col = (row != NULL) ? lv_obj_get_child(row, 0) : NULL;
        lv_obj_t *l = (col != NULL) ? lv_obj_get_child(col, 0) : NULL;
        if (l != NULL && lv_label_get_long_mode(l) != mode) {
            lv_label_set_long_mode(l, mode);
        }
    }
}

void ui_vlist_set_row_gap(ui_vlist_t *v, int32_t gap)
{
    if (v == NULL || gap < 0) return;
    int32_t stride = v->row_h > 0 ? v->row_h : UI_MENU_ROW_H;
    if (gap >= stride) gap = stride - 1;
    v->row_gap = gap;
    int32_t rh = stride - gap;
    for (uint32_t i = 0; i < v->pool; i++) {
        if (v->rows[i] != NULL) {
            lv_obj_set_height(v->rows[i], rh);
        }
    }
}

int32_t ui_vlist_row_height(const ui_vlist_t *v)
{
    return v != NULL ? v->row_h : 0;
}

uint32_t ui_vlist_count(const ui_vlist_t *v)
{
    return v != NULL ? v->count : 0;
}

uint32_t ui_vlist_first_index(const ui_vlist_t *v)
{
    return v != NULL ? v->first : 0;
}

void ui_vlist_scroll_by(ui_vlist_t *v, int32_t dy)
{
    if (v == NULL || dy == 0) return;
    lv_obj_scroll_by(v->viewport, 0, dy, LV_ANIM_OFF);
    v->last_scroll_tick = 0;   /* 圆环/索引的程序化滚动不锁点击 */
}

bool ui_vlist_is_scrolling(const ui_vlist_t *v)
{
    if (v == NULL) return false;
    return v->last_scroll_tick != 0 &&
           lv_tick_elaps(v->last_scroll_tick) < 300;
}

lv_obj_t *ui_vlist_row(ui_vlist_t *v, uint32_t i)
{
    if (v == NULL || i >= v->pool) return NULL;
    return v->rows[i];
}

lv_obj_t *ui_vlist_row_for_index(ui_vlist_t *v, uint32_t idx)
{
    if (v == NULL) return NULL;
    for (uint32_t j = 0; j < v->pool; j++) {
        if (v->row_idx[j] == idx) return v->rows[j];
    }
    return NULL;
}
