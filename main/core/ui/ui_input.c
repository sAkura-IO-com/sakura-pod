/**
 * @file ui_input.c
 * @brief 定制滑动键盘（键位布局参考 LVGL keyboard，触摸交互为按住滑动选择）
 *
 * 交互：按住不松手 → 在键面上滑动 → 右上角白底黑字方框实时显示当前键 →
 *       松手提交该键。右上角框全程可见，移动过程中不销毁/不隐藏，避免闪烁。
 */
#include "core/ui/ui_input.h"

#include <stdio.h>
#include <string.h>

#include "core/ui/ui_font.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"

#include "esp_log.h"
#include "lvgl.h"

static const char *TAG = "ui_input";

#define KB_TOP        150
#define KB_ROWS       6
#define KB_COLS       10
#define KB_CHAR_H     44
#define KB_CHAR_GAP   5
#define PREVIEW_SIZE  112

typedef enum {
    KT_CHAR = 0,
    KT_SPACE,
    KT_BACK,
    KT_SHIFT,
    KT_MODE,
    KT_OK,
    KT_CANCEL,
} key_type_t;

typedef struct {
    key_type_t type;
    char ch;
    const char *label;
} keydef_t;

static lv_obj_t *s_root;
static lv_obj_t *s_kb;
static lv_obj_t *s_text_label;
static lv_obj_t *s_preview_box;
static lv_obj_t *s_preview_label;
static lv_obj_t *s_key_obj[KB_ROWS][KB_COLS];
static keydef_t s_keys[KB_ROWS][KB_COLS];
static int s_key_count[KB_ROWS];

static ui_input_done_cb_t s_cb;
static void *s_cb_ctx;
static char s_buf[256];
static size_t s_max_len = 255;
static bool s_password;
static bool s_upper;
static bool s_symbols;
static bool s_touching;
static int s_sel_row = -1;
static int s_sel_col = -1;

/* ------------------------------------------------------------------ */
/* 键位表                                                              */
/* ------------------------------------------------------------------ */

static void set_char_row(int row, const char *chars, int count, bool upper)
{
    s_key_count[row] = count;
    for (int i = 0; i < count; i++) {
        s_keys[row][i].type = KT_CHAR;
        char c = chars[i];
        if (upper && c >= 'a' && c <= 'z') {
            c = (char)(c - 'a' + 'A');
        }
        s_keys[row][i].ch = c;
        s_keys[row][i].label = NULL;
    }
}

static void build_keymap(void)
{
    memset(s_keys, 0, sizeof(s_keys));
    if (!s_symbols) {
        set_char_row(0, "1234567890", 10, false);
        set_char_row(1, "qwertyuiop", 10, s_upper);
        set_char_row(2, "asdfghjkl.", 10, s_upper);
        set_char_row(3, "zxcvbnm,?!", 10, s_upper);
    } else {
        set_char_row(0, "!@#$%^&*()", 10, false);
        set_char_row(1, "-_=+[]{};:", 10, false);
        set_char_row(2, "'\"<>?/\\|`~", 10, false);
        set_char_row(3, ".,!?;:'\"()", 10, false);
    }

    s_key_count[4] = 4;
    s_keys[4][0] = (keydef_t){ .type = KT_SHIFT, .label = "Aa" };
    s_keys[4][1] = (keydef_t){ .type = KT_MODE,
                               .label = s_symbols ? "abc" : "123" };
    s_keys[4][2] = (keydef_t){ .type = KT_SPACE, .label = "空格" };
    s_keys[4][3] = (keydef_t){ .type = KT_BACK, .label = "删除" };

    s_key_count[5] = 2;
    s_keys[5][0] = (keydef_t){ .type = KT_CANCEL, .label = "取消" };
    s_keys[5][1] = (keydef_t){ .type = KT_OK, .label = "确定" };
}

static const char *key_text(const keydef_t *k, char *buf, size_t len)
{
    if (k->type == KT_CHAR) {
        buf[0] = k->ch;
        buf[1] = '\0';
        return buf;
    }
    return k->label != NULL ? k->label : "";
}

/* ------------------------------------------------------------------ */
/* 文本显示 / 预览                                                     */
/* ------------------------------------------------------------------ */

static void update_text_display(void)
{
    const size_t n = strlen(s_buf);
    char disp[sizeof(s_buf)];
    if (s_password) {
        size_t m = n < sizeof(disp) - 1 ? n : sizeof(disp) - 1;
        memset(disp, '*', m);
        disp[m] = '\0';
    } else {
        snprintf(disp, sizeof(disp), "%s", s_buf);
    }
    const size_t len = strlen(disp);
    const char *show = (len > 24) ? disp + (len - 24) : disp;
    lv_label_set_text(s_text_label, show);
}

static void preview_show(bool show)
{
    if (s_preview_box == NULL) return;
    if (show) {
        lv_obj_clear_flag(s_preview_box, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_preview_box, LV_OBJ_FLAG_HIDDEN);
    }
}

static void preview_set_text(const char *text)
{
    if (s_preview_label != NULL && text != NULL &&
        strcmp(lv_label_get_text(s_preview_label), text) != 0) {
        lv_label_set_text(s_preview_label, text);
    }
}

static void highlight_clear(void)
{
    if (s_sel_row >= 0 && s_sel_col >= 0 &&
        s_key_obj[s_sel_row][s_sel_col] != NULL) {
        lv_obj_t *o = s_key_obj[s_sel_row][s_sel_col];
        lv_obj_set_style_bg_color(o, lv_color_hex(UI_COLOR_SURFACE), 0);
        lv_obj_t *lbl = lv_obj_get_child(o, 0);
        if (lbl != NULL) {
            lv_obj_set_style_text_color(lbl, lv_color_hex(UI_COLOR_TEXT), 0);
        }
    }
    s_sel_row = -1;
    s_sel_col = -1;
}

static void highlight_set(int row, int col)
{
    if (row == s_sel_row && col == s_sel_col) {
        return;
    }
    highlight_clear();
    lv_obj_t *o = s_key_obj[row][col];
    if (o == NULL) {
        return;
    }
    lv_obj_set_style_bg_color(o, lv_color_hex(0xFFFFFF), 0);
    lv_obj_t *lbl = lv_obj_get_child(o, 0);
    if (lbl != NULL) {
        lv_obj_set_style_text_color(lbl, lv_color_hex(0x000000), 0);
    }
    s_sel_row = row;
    s_sel_col = col;
}

/* ------------------------------------------------------------------ */
/* 键位绘制                                                            */
/* ------------------------------------------------------------------ */

static void keys_build(void)
{
    lv_obj_clean(s_kb);
    memset(s_key_obj, 0, sizeof(s_key_obj));
    build_keymap();
    s_sel_row = -1;
    s_sel_col = -1;

    for (int r = 0; r < KB_ROWS; r++) {
        const int count = s_key_count[r];
        int kw, gap, kh, y;
        if (r < 4) {
            kw = 42;
            gap = 3;
            kh = KB_CHAR_H;
            y = r * (KB_CHAR_H + KB_CHAR_GAP);
        } else if (r == 4) {
            kw = 108;
            gap = 4;
            kh = 48;
            y = 4 * (KB_CHAR_H + KB_CHAR_GAP);
        } else {
            kw = 218;
            gap = 6;
            kh = 58;
            y = 4 * (KB_CHAR_H + KB_CHAR_GAP) + 48 + 6;
        }
        const int row_w = count * kw + (count - 1) * gap;
        const int x0 = (UI_SCREEN_W - row_w) / 2;

        for (int c = 0; c < count; c++) {
            lv_obj_t *key = lv_obj_create(s_kb);
            lv_obj_remove_flag(key, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_remove_flag(key, LV_OBJ_FLAG_CLICKABLE);  /* 命中测试走键盘根 */
            lv_obj_set_size(key, kw, kh);
            lv_obj_set_pos(key, x0 + c * (kw + gap), y);
            lv_obj_set_style_bg_color(key, lv_color_hex(UI_COLOR_SURFACE), 0);
            lv_obj_set_style_bg_opa(key, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(key, 0, 0);
            lv_obj_set_style_outline_width(key, 0, 0);
            lv_obj_set_style_shadow_width(key, 0, 0);
            lv_obj_set_style_radius(key, 10, 0);
            lv_obj_set_style_pad_all(key, 0, 0);

            char tmp[4];
            const char *txt = key_text(&s_keys[r][c], tmp, sizeof(tmp));
            const lv_font_t *f = (s_keys[r][c].type == KT_CHAR)
                                     ? ui_font_body()
                                     : ui_font_caption();
            lv_obj_t *lbl = ui_label(key, txt, f, UI_COLOR_TEXT);
            lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_center(lbl);
            s_key_obj[r][c] = key;
        }
    }
}

/* ------------------------------------------------------------------ */
/* 输入提交                                                            */
/* ------------------------------------------------------------------ */

static void input_close_and_notify(bool accepted)
{
    ui_input_done_cb_t cb = s_cb;
    void *ctx = s_cb_ctx;
    char text[sizeof(s_buf)];
    snprintf(text, sizeof(text), "%s", s_buf);
    ui_input_close();
    if (cb != NULL) {
        cb(text, accepted, ctx);
    }
}

static void key_activate(int row, int col)
{
    if (row < 0 || col < 0 || row >= KB_ROWS || col >= s_key_count[row]) {
        return;
    }
    const keydef_t *k = &s_keys[row][col];
    const size_t len = strlen(s_buf);
    switch (k->type) {
    case KT_CHAR:
        if (len < s_max_len && len < sizeof(s_buf) - 1) {
            s_buf[len] = k->ch;
            s_buf[len + 1] = '\0';
            update_text_display();
        }
        break;
    case KT_SPACE:
        if (len < s_max_len && len < sizeof(s_buf) - 1) {
            s_buf[len] = ' ';
            s_buf[len + 1] = '\0';
            update_text_display();
        }
        break;
    case KT_BACK:
        if (len > 0) {
            s_buf[len - 1] = '\0';
            update_text_display();
        }
        break;
    case KT_SHIFT:
        s_upper = !s_upper;
        keys_build();
        break;
    case KT_MODE:
        s_symbols = !s_symbols;
        s_upper = false;
        keys_build();
        break;
    case KT_OK:
        input_close_and_notify(true);
        break;
    case KT_CANCEL:
        input_close_and_notify(false);
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 触摸：按住滑动，松手提交                                             */
/* ------------------------------------------------------------------ */

static bool hit_key(lv_indev_t *indev, int *row, int *col)
{
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    for (int r = KB_ROWS - 1; r >= 0; r--) {
        for (int c = s_key_count[r] - 1; c >= 0; c--) {
            lv_obj_t *o = s_key_obj[r][c];
            if (o == NULL) continue;
            lv_area_t a;
            lv_obj_get_coords(o, &a);
            if (p.x >= a.x1 && p.x <= a.x2 && p.y >= a.y1 && p.y <= a.y2) {
                *row = r;
                *col = c;
                return true;
            }
        }
    }
    return false;
}

static void kb_event_cb(lv_event_t *e)
{
    const lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_event_get_indev(e);
    if (indev == NULL) return;
    int r = -1, c = -1;

    switch (code) {
    case LV_EVENT_PRESSED:
        s_touching = true;
        preview_show(true);
        if (hit_key(indev, &r, &c)) {
            highlight_set(r, c);
            char tmp[4];
            preview_set_text(key_text(&s_keys[r][c], tmp, sizeof(tmp)));
        } else {
            highlight_clear();
            preview_set_text("");
        }
        break;
    case LV_EVENT_PRESSING:
        if (!s_touching) break;
        if (hit_key(indev, &r, &c)) {
            if (r != s_sel_row || c != s_sel_col) {
                highlight_set(r, c);
                char tmp[4];
                preview_set_text(key_text(&s_keys[r][c], tmp, sizeof(tmp)));
            }
        } else {
            /* 手指在键缝间：只取消高亮，右上角预览保持最后一键，避免闪烁 */
            highlight_clear();
        }
        break;
    case LV_EVENT_RELEASED:
    case LV_EVENT_PRESS_LOST:
        if (s_touching) {
            const int row = s_sel_row;
            const int col = s_sel_col;
            highlight_clear();
            preview_set_text("");
            preview_show(false);
            if (row >= 0 && col >= 0) {
                key_activate(row, col);
            }
        }
        s_touching = false;
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 公共 API                                                            */
/* ------------------------------------------------------------------ */

void ui_input_close(void)
{
    if (s_root != NULL) {
        lv_obj_delete_async(s_root);
        s_root = NULL;
        s_kb = NULL;
        s_text_label = NULL;
        s_preview_box = NULL;
        s_preview_label = NULL;
    }
    s_cb = NULL;
    s_cb_ctx = NULL;
    s_touching = false;
    s_sel_row = -1;
    s_sel_col = -1;
}

bool ui_input_is_open(void)
{
    return s_root != NULL;
}

void ui_input_open(const char *title, const char *initial, size_t max_len,
                   bool password, ui_input_done_cb_t cb, void *ctx)
{
    if (s_root != NULL) {
        ui_input_close();
    }
    s_cb = cb;
    s_cb_ctx = ctx;
    s_password = password;
    s_upper = false;
    s_symbols = false;
    s_max_len = (max_len > 0 && max_len < sizeof(s_buf)) ? max_len
                                                         : sizeof(s_buf) - 1;
    snprintf(s_buf, sizeof(s_buf), "%s", initial != NULL ? initial : "");
    if (strlen(s_buf) > s_max_len) {
        s_buf[s_max_len] = '\0';
    }

    s_root = lv_obj_create(lv_layer_top());
    lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_root, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_pos(s_root, 0, 0);
    lv_obj_set_style_bg_color(s_root, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_root, 0, 0);
    lv_obj_set_style_radius(s_root, 0, 0);
    lv_obj_set_style_pad_all(s_root, 0, 0);

    lv_obj_t *t = ui_label(s_root, title != NULL ? title : "输入",
                           ui_font_body(), UI_COLOR_TEXT);
    lv_obj_set_width(t, 300);
    lv_obj_set_pos(t, 10, 8);

    /* 右上角：白色正方形悬浮预览 */
    s_preview_box = lv_obj_create(s_root);
    lv_obj_remove_flag(s_preview_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_preview_box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(s_preview_box, PREVIEW_SIZE, PREVIEW_SIZE);
    lv_obj_set_pos(s_preview_box, UI_SCREEN_W - PREVIEW_SIZE - 8, 4);
    lv_obj_set_style_bg_color(s_preview_box, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(s_preview_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_preview_box, 0, 0);
    lv_obj_set_style_border_opa(s_preview_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_outline_width(s_preview_box, 0, 0);
    lv_obj_set_style_outline_opa(s_preview_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(s_preview_box, 0, 0);
    lv_obj_set_style_shadow_opa(s_preview_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(s_preview_box, 14, 0);
    lv_obj_set_style_pad_all(s_preview_box, 0, 0);
    s_preview_label = ui_label(s_preview_box, "", ui_font_title(), 0x000000);
    lv_obj_set_style_text_align(s_preview_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(s_preview_label);
    lv_obj_add_flag(s_preview_box, LV_OBJ_FLAG_HIDDEN);

    /* 文本显示框 */
    lv_obj_t *box = lv_obj_create(s_root);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(box, 310, 60);
    lv_obj_set_pos(box, 10, 48);
    lv_obj_set_style_bg_color(box, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_radius(box, 14, 0);
    lv_obj_set_style_pad_all(box, 10, 0);
    s_text_label = ui_label(box, "", ui_font_body(), UI_COLOR_TEXT);
    lv_obj_set_width(s_text_label, 290);
    lv_obj_set_style_text_align(s_text_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(s_text_label, LV_LABEL_LONG_CLIP);
    lv_obj_align(s_text_label, LV_ALIGN_RIGHT_MID, 0, 0);

    /* 键盘触摸面 */
    s_kb = lv_obj_create(s_root);
    lv_obj_remove_flag(s_kb, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_kb, UI_SCREEN_W, UI_SCREEN_H - KB_TOP - 2);
    lv_obj_set_pos(s_kb, 0, KB_TOP);
    lv_obj_set_style_bg_opa(s_kb, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_kb, 0, 0);
    lv_obj_set_style_radius(s_kb, 0, 0);
    lv_obj_set_style_pad_all(s_kb, 0, 0);
    lv_obj_add_flag(s_kb, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_kb, LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(s_kb, kb_event_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_kb, kb_event_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_kb, kb_event_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_kb, kb_event_cb, LV_EVENT_PRESS_LOST, NULL);

    keys_build();
    update_text_display();
    ESP_LOGI(TAG, "input open: %s", title != NULL ? title : "");
}
