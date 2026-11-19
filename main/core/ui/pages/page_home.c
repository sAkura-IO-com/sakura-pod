/**
 * @file page_home.c
 * @brief 首页：负一屏（小组件）/ 表盘 / 活动 / 快捷卡片
 *
 * 纯黑底、无背景图；时间用 112px TinyTTF，电量用细弧表示。
 * 每个子页都保持轻量（< 20 个对象），横向滑动交给 LVGL 原生 scroll + snap。
 * RTC 由 core/hardware/rtc.c 提供，每秒读一次，只在分钟变化时更新文本。
 */
#include "core/ui/pages/page_home.h"

#include "core/hardware/rtc.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"

static const char *TAG = "page_home";

#define HOME_PAGES 4

static lv_obj_t *s_dots = NULL;
static lv_obj_t *s_time_label = NULL;
static lv_obj_t *s_date_label = NULL;
static char s_last_time[16] = "";
static char s_last_date[48] = "";

static const char *k_weekday[] = {
    "周日", "周一", "周二", "周三", "周四", "周五", "周六",
};

static lv_obj_t *subpage_add(lv_obj_t *pager)
{
    lv_obj_t *page = lv_obj_create(pager);
    lv_obj_set_size(page, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_style_bg_opa(page, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(page, 0, 0);
    lv_obj_set_style_radius(page, 0, 0);
    lv_obj_set_style_pad_all(page, 0, 0);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_CLICKABLE);   /* 按压交给 pager */
    lv_obj_add_flag(page, LV_OBJ_FLAG_SNAPPABLE);
    return page;
}

/* ------------------------------------------------------------------ */
/* 负一屏：2×2 小组件                                                   */
/* ------------------------------------------------------------------ */

static void widget_card(lv_obj_t *parent, const char *icon, const char *title,
                        const char *value, uint32_t accent)
{
    lv_obj_t *card = ui_card(parent, 200, 190);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(card, 8, 0);

    lv_obj_t *ic = ui_label(card, icon, ui_font_title(), accent);
    lv_obj_t *tt = ui_label(card, title, ui_font_caption(), UI_COLOR_TEXT_2);
    lv_obj_t *vv = ui_label(card, value, ui_font_title(), UI_COLOR_TEXT);
    (void)ic;
    (void)tt;
    (void)vv;
}

static void build_widgets(lv_obj_t *page)
{
    lv_obj_t *grid = lv_obj_create(page);
    lv_obj_remove_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(grid, UI_PAGE_PAD_X, 24);
    lv_obj_set_size(grid, UI_SCREEN_W - 2 * UI_PAGE_PAD_X, 400);
    lv_obj_set_style_bg_opa(grid, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(grid, 0, 0);
    lv_obj_set_style_radius(grid, 0, 0);
    lv_obj_set_style_pad_all(grid, 0, 0);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(grid, 12, 0);
    lv_obj_set_style_pad_row(grid, 12, 0);

    widget_card(grid, LV_SYMBOL_EYE_OPEN, "天气", "22°C", UI_COLOR_ACCENT);
    widget_card(grid, LV_SYMBOL_AUDIO, "音乐", "未播放", UI_COLOR_TEXT);
    widget_card(grid, LV_SYMBOL_BELL, "日程", "3 项", UI_COLOR_WARN);
    widget_card(grid, LV_SYMBOL_SETTINGS, "快捷", "设置", UI_COLOR_TEXT_2);
}

/* ------------------------------------------------------------------ */
/* 表盘                                                                 */
/* ------------------------------------------------------------------ */

static void build_watchface(lv_obj_t *page)
{
    lv_obj_t *arc = lv_arc_create(page);
    lv_obj_set_size(arc, 340, 340);
    lv_obj_center(arc);
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 6, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, lv_color_hex(UI_COLOR_SURFACE_2), LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 6, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, lv_color_hex(UI_COLOR_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_arc_set_bg_angles(arc, 135, 45);
    lv_arc_set_range(arc, 0, 100);
    lv_arc_set_value(arc, 76);

    s_time_label = ui_label(page, "--:--", ui_font_display(), UI_COLOR_TEXT);
    lv_obj_align(s_time_label, LV_ALIGN_CENTER, 0, -75);

    s_date_label = ui_label(page, "正在校时", ui_font_body(), UI_COLOR_TEXT);
    lv_obj_align(s_date_label, LV_ALIGN_CENTER, 0, 40);

    lv_obj_t *steps = ui_label(page, "8,420 步", ui_font_caption(), UI_COLOR_TEXT_2);
    lv_obj_align(steps, LV_ALIGN_CENTER, 0, 95);

    lv_obj_t *batt = ui_label(page, LV_SYMBOL_BATTERY_FULL " 76%", ui_font_caption(),
                              UI_COLOR_TEXT_2);
    lv_obj_align(batt, LV_ALIGN_CENTER, 0, 140);
}

static void build_activity(lv_obj_t *page)
{
    lv_obj_t *card = ui_card(page, 380, 300);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, -10);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(card, 10, 0);

    ui_label(card, "活动", ui_font_title(), UI_COLOR_TEXT);
    ui_label_wrap(card, "步数\t8,420\n心率\t72 bpm\n卡路里\t312 kcal\n站立\t9 小时",
                  ui_font_body(), UI_COLOR_TEXT_2, 300);
}

static void build_quick(lv_obj_t *page)
{
    lv_obj_t *card = ui_card(page, 380, 300);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, -10);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(card, 10, 0);

    ui_label(card, "快捷卡片", ui_font_title(), UI_COLOR_TEXT);
    ui_label_wrap(card, "音乐 · 未在播放\n天气 · 22°C 晴\n\n左右滑动切换首页",
                  ui_font_body(), UI_COLOR_TEXT_2, 300);
}

/* ------------------------------------------------------------------ */
/* 时钟 / 分页                                                          */
/* ------------------------------------------------------------------ */

static void clock_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    if (!rtc_is_ready()) {
        return;
    }
    rtc_time_t t;
    if (rtc_get_time(&t) != ESP_OK) {
        return;
    }

    char buf[16];
    snprintf(buf, sizeof(buf), "%02u:%02u", t.hour, t.minute);
    if (strcmp(buf, s_last_time) != 0) {
        lv_label_set_text(s_time_label, buf);
        snprintf(s_last_time, sizeof(s_last_time), "%s", buf);
    }

    uint8_t wd = t.weekday <= 6 ? t.weekday : 0;
    char dbuf[40];
    snprintf(dbuf, sizeof(dbuf), "%u月%u日 · %s", t.month, t.day, k_weekday[wd]);
    if (strcmp(dbuf, s_last_date) != 0) {
        lv_label_set_text(s_date_label, dbuf);
        snprintf(s_last_date, sizeof(s_last_date), "%s", dbuf);
    }
}

static void pager_scroll_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_SCROLL) {
        return;
    }
    lv_obj_t *pager = lv_event_get_target(e);
    const int32_t x = lv_obj_get_scroll_x(pager);
    uint32_t idx = (uint32_t)((x + UI_SCREEN_W / 2) / UI_SCREEN_W);
    if (idx >= HOME_PAGES) {
        idx = HOME_PAGES - 1;
    }
    ui_dots_set(s_dots, idx);
}

void page_home_build(lv_obj_t *pager)
{
    lv_obj_t *p_widgets = subpage_add(pager);
    lv_obj_t *p_watch = subpage_add(pager);
    lv_obj_t *p_activity = subpage_add(pager);
    lv_obj_t *p_quick = subpage_add(pager);

    build_widgets(p_widgets);
    build_watchface(p_watch);
    build_activity(p_activity);
    build_quick(p_quick);

    /* 圆点放在首页容器（pager 的父对象）上，不随横向滑动 */
    s_dots = ui_dots(lv_obj_get_parent(pager), HOME_PAGES);
    lv_obj_align(s_dots, LV_ALIGN_BOTTOM_MID, 0, -8);
    lv_obj_add_event_cb(pager, pager_scroll_cb, LV_EVENT_SCROLL, NULL);

    /* 初始停在表盘（index 1），负一屏在左边 */
    lv_obj_update_layout(pager);
    lv_obj_scroll_to_view(p_watch, LV_ANIM_OFF);
    ui_dots_set(s_dots, 1);

    lv_timer_create(clock_timer_cb, 1000, NULL);

    ESP_LOGI(TAG, "home pages built (%d, initial=watchface)", HOME_PAGES);
}
