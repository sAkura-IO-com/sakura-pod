/**
 * @file novel_ime.c
 * @brief lvgl_pinyin_ime 封装：460x460 全屏输入浮层（26 键，项目自带 CJK 字体）
 */
#include "core/ui/novel_ime.h"

#include <stdio.h>
#include <string.h>

#include "lvgl.h"

#include "lvgl_pinyin_ime/lv_pinyin_ime.h"

#include "core/ui/ui_font.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"

#include "esp_log.h"

static const char *TAG = "novel_ime";

/* 让 gen_ui_fonts.sh 把输入法用到的中文/符号纳入系统烘焙字体（小字体用于键盘图标与键名） */
__attribute__((unused)) static const char *k_ime_charset_hint =
    "分词 拼音 空格 选拼音 更多 其他符号 返回 参考行 符 语音 中 分隔 上一页 下一页";

static lv_obj_t *s_root;
static lv_obj_t *s_ta;
static novel_ime_done_cb_t s_cb;
static void *s_ctx;
static char s_buf[256];

bool novel_ime_is_open(void)
{
    return s_root != NULL;
}

static void finish(bool accepted)
{
    if (s_root == NULL) {
        return;
    }
    const char *txt = (s_ta != NULL) ? lv_textarea_get_text(s_ta) : "";
    snprintf(s_buf, sizeof(s_buf), "%s", txt != NULL ? txt : "");

    novel_ime_done_cb_t cb = s_cb;
    void *ctx = s_ctx;
    lv_obj_t *root = s_root;

    s_root = NULL;
    s_ta = NULL;
    s_cb = NULL;
    s_ctx = NULL;

    lv_obj_delete(root);
    if (cb != NULL) {
        cb(s_buf, accepted, ctx);
    }
}

static void cancel_cb(lv_event_t *e)
{
    (void)e;
    finish(false);
}

static void ok_cb(lv_event_t *e)
{
    (void)e;
    finish(true);
}

static void ready_cb(lv_event_t *e)
{
    (void)e;
    finish(true);
}

void novel_ime_open(const char *title, const char *initial, size_t max_len,
                    novel_ime_done_cb_t cb, void *ctx)
{
    if (s_root != NULL) {
        return;
    }
    s_cb = cb;
    s_ctx = ctx;

    lv_obj_t *root = lv_obj_create(lv_layer_top());
    s_root = root;
    lv_obj_set_size(root, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_pos(root, 0, 0);
    lv_obj_set_style_bg_color(root, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_radius(root, 0, 0);
    lv_obj_set_style_pad_all(root, 8, 0);
    lv_obj_set_style_pad_row(root, 6, 0);
    lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    /* 顶部：标题 + 取消/确定 */
    lv_obj_t *bar = lv_obj_create(root);
    lv_obj_set_size(bar, UI_SCREEN_W - 16, 44);
    lv_obj_set_style_bg_opa(bar, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

    ui_label(bar, title != NULL ? title : "输入", ui_font_novel(), UI_COLOR_TEXT_2);

    lv_obj_t *btns = lv_obj_create(bar);
    lv_obj_set_size(btns, 180, 44);
    lv_obj_set_style_bg_opa(btns, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(btns, 0, 0);
    lv_obj_set_style_pad_all(btns, 0, 0);
    lv_obj_set_style_pad_column(btns, 8, 0);
    lv_obj_set_flex_flow(btns, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btns, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(btns, LV_OBJ_FLAG_SCROLLABLE);
    ui_button(btns, "取消", 80, 40, cancel_cb);
    ui_button(btns, "确定", 80, 40, ok_cb);

    /* 输入框 */
    s_ta = lv_textarea_create(root);
    lv_obj_set_width(s_ta, UI_SCREEN_W - 16);
    lv_obj_set_height(s_ta, 44);
    lv_textarea_set_one_line(s_ta, true);
    lv_textarea_set_max_length(s_ta, (uint32_t)(max_len != 0 ? max_len : 64));
    lv_textarea_set_placeholder_text(s_ta, title != NULL ? title : "输入");
    if (initial != NULL) {
        lv_textarea_set_text(s_ta, initial);
    }

    /* 键盘：big 用小说字库（候选/提交中文），small 用系统烘焙字体（含 LV_SYMBOL 图标，
     * 避免输入法按键图标显示成方块）。候选栏固定，仅按键区横向滚动。 */
    lv_pinyin_ime_set_fonts(ui_font_novel(), ui_font_caption());
    lv_pinyin_ime_set_fit_height(330);
    lv_pinyin_ime_set_key_width(720);

    lv_obj_t *ime = lv_pinyin_ime_create(root);
    if (ime == NULL) {
        ESP_LOGE(TAG, "pinyin IME create failed: engine/dict not ready (检查 dict 分区是否已烧录)");
        ui_label(root, "输入法不可用：词典未加载", ui_font_novel(), UI_COLOR_WARN);
        return;
    }
    lv_obj_set_width(ime, UI_SCREEN_W - 16);
    lv_obj_set_pos(ime, 0, 0);
    lv_pinyin_ime_attach(ime, s_ta);
    lv_pinyin_ime_set_mode(ime, LV_PINYIN_IME_MODE_K26);
    lv_pinyin_ime_set_lang(ime, LV_PINYIN_IME_LANG_CN);
    lv_obj_add_event_cb(ime, ready_cb, lv_pinyin_ime_event_ready(), NULL);
}

void novel_ime_close(void)
{
    finish(false);
}
