/**
 * @file ui_toast.c
 * @brief 全局轻提示实现（移植自旧项目，字体换成本项目 2bpp 位图字体）
 */
#include "core/ui/ui_toast.h"

#include <stdio.h>

#include "core/ui/ui_font.h"
#include "core/ui/ui_theme.h"
#include "esp_log.h"
#include "lvgl.h"

static const char *TAG = "toast";

#define TOAST_BG_COLOR       lv_color_hex(0x555555)
#define TOAST_RING_BG_COLOR  lv_color_hex(0x8A8A8A)
#define TOAST_RING_COLOR     lv_color_hex(0xFFC000)
#define TOAST_DURATION_MS    2000
#define TOAST_TICK_MS        100
#define TOAST_SLIDE_PX       120
#define TOAST_SLIDE_IN_MS    240
#define TOAST_SLIDE_OUT_MS   220
#define TOAST_BOTTOM_MARGIN  40
#define TOAST_RING_SIZE      20
#define TOAST_RING_WIDTH     3
#define TOAST_TEXT_MAX       128

static lv_obj_t *s_toast;
static lv_obj_t *s_label;
static lv_obj_t *s_arc;
static lv_timer_t *s_timer;
static char s_text[TOAST_TEXT_MAX];
static int32_t s_remain_ms;
static uint32_t s_duration_ms = TOAST_DURATION_MS;
static bool s_hidden = true;

static void toast_slide_anim_cb(void *var, int32_t value)
{
    lv_obj_set_style_translate_y((lv_obj_t *)var, value, 0);
}

static void toast_hide_ready_cb(lv_anim_t *a)
{
    (void)a;
    lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_translate_y(s_toast, 0, 0);
    s_hidden = true;
}

static void toast_slide_in(void)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_toast);
    lv_anim_set_exec_cb(&a, toast_slide_anim_cb);
    lv_anim_set_values(&a, TOAST_SLIDE_PX, 0);
    lv_anim_set_time(&a, TOAST_SLIDE_IN_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void toast_slide_out(void)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_toast);
    lv_anim_set_exec_cb(&a, toast_slide_anim_cb);
    lv_anim_set_ready_cb(&a, toast_hide_ready_cb);
    lv_anim_set_values(&a, 0, TOAST_SLIDE_PX);
    lv_anim_set_time(&a, TOAST_SLIDE_OUT_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in);
    lv_anim_start(&a);
}

static void toast_timer_cb(lv_timer_t *timer)
{
    if (s_remain_ms <= 0) {
        lv_timer_pause(timer);
        return;
    }
    s_remain_ms -= TOAST_TICK_MS;
    if (s_remain_ms <= 0) {
        s_remain_ms = 0;
        lv_arc_set_value(s_arc, 0);
        lv_timer_pause(timer);
        toast_slide_out();
        return;
    }
    lv_arc_set_value(s_arc, s_remain_ms * 100 / (int32_t)s_duration_ms);
}

static void toast_create(void)
{
    lv_obj_t *top = lv_layer_top();

    s_toast = lv_obj_create(top);
    lv_obj_set_size(s_toast, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(s_toast, UI_SCREEN_W - 2 * UI_PAGE_PAD_X, 0);
    lv_obj_set_style_bg_color(s_toast, TOAST_BG_COLOR, 0);
    lv_obj_set_style_bg_opa(s_toast, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_toast, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(s_toast, 0, 0);
    lv_obj_set_style_pad_all(s_toast, 0, 0);
    lv_obj_set_style_pad_left(s_toast, 20, 0);
    lv_obj_set_style_pad_right(s_toast, 14, 0);
    lv_obj_set_style_pad_top(s_toast, 10, 0);
    lv_obj_set_style_pad_bottom(s_toast, 10, 0);
    lv_obj_set_style_pad_column(s_toast, 12, 0);
    lv_obj_set_flex_flow(s_toast, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_toast, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(s_toast, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_scrollbar_mode(s_toast, LV_SCROLLBAR_MODE_OFF);

    s_label = lv_label_create(s_toast);
    lv_label_set_text(s_label, "");
    lv_label_set_long_mode(s_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_max_width(s_label, UI_SCREEN_W - 2 * UI_PAGE_PAD_X - 76, 0);
    lv_obj_set_style_text_font(s_label, ui_font_body(), 0);
    lv_obj_set_style_text_color(s_label, lv_color_white(), 0);

    s_arc = lv_arc_create(s_toast);
    lv_obj_set_size(s_arc, TOAST_RING_SIZE, TOAST_RING_SIZE);
    lv_obj_remove_style(s_arc, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(s_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_color(s_arc, TOAST_RING_BG_COLOR, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_arc, TOAST_RING_WIDTH, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(s_arc, true, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_arc, TOAST_RING_COLOR, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(s_arc, TOAST_RING_WIDTH, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_arc, true, LV_PART_INDICATOR);
    lv_arc_set_rotation(s_arc, 270);
    lv_arc_set_bg_angles(s_arc, 0, 360);
    lv_arc_set_range(s_arc, 0, 100);
    lv_arc_set_value(s_arc, 100);

    lv_obj_align(s_toast, LV_ALIGN_BOTTOM_MID, 0, -TOAST_BOTTOM_MARGIN);
    s_timer = lv_timer_create(toast_timer_cb, TOAST_TICK_MS, NULL);
    if (s_timer != NULL) lv_timer_pause(s_timer);
    ESP_LOGI(TAG, "toast created");
}

void ui_toast_show(const char *text)
{
    ui_toast_show_ms(text, TOAST_DURATION_MS);
}

void ui_toast_show_ms(const char *text, uint32_t duration_ms)
{
    if (text == NULL) {
        return;
    }
    if (s_toast == NULL) {
        toast_create();
    }

    lv_obj_move_foreground(s_toast);
    lv_anim_del(s_toast, toast_slide_anim_cb);
    lv_obj_set_style_translate_y(s_toast, 0, 0);

    snprintf(s_text, sizeof(s_text), "%s", text);
    lv_label_set_text(s_label, s_text);
    lv_obj_align(s_toast, LV_ALIGN_BOTTOM_MID, 0, -TOAST_BOTTOM_MARGIN);

    s_duration_ms = (duration_ms > 0) ? duration_ms : TOAST_DURATION_MS;
    s_remain_ms = (int32_t)s_duration_ms;
    lv_arc_set_value(s_arc, 100);
    if (s_timer != NULL) lv_timer_resume(s_timer);

    if (s_hidden) {
        lv_obj_clear_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
        toast_slide_in();
    }
    s_hidden = false;
    ESP_LOGI(TAG, "toast (%u ms): %s", (unsigned)s_duration_ms, s_text);
}

bool ui_toast_is_shown(void)
{
    return (s_toast != NULL) && !s_hidden;
}
