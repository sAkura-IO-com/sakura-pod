/**
 * @file app_keys.c
 * @brief “密钥”应用页（Pico Keys / FIDO 状态显示）
 *
 * 只依赖 core/api/pod.h。UP（用户确认）请求由全局提示 ui_fido_prompt
 * 在任何页面全屏接管（息屏时自动唤醒），本页只显示栈状态与指示灯语义。
 */
#include "core/ui/apps/app_keys.h"

#include "core/api/pod.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"

#include "lvgl.h"

static ui_page_t *s_page;

static lv_obj_t *s_status_row;
static lv_obj_t *s_mode_row;
static lv_timer_t *s_refresh_timer;

static const char *led_mode_text(pod_fido_led_mode_t m)
{
    switch (m) {
    case POD_FIDO_LED_MOUNTED:
        return "就绪";
    case POD_FIDO_LED_PROCESSING:
        return "处理中";
    case POD_FIDO_LED_SUSPENDED:
        return "已挂起";
    case POD_FIDO_LED_IDLE:
    default:
        return "闲置";
    }
}

static void refresh(void)
{
    if (s_page == NULL) {
        return;
    }
    if (!pod_fido_is_started()) {
        ui_config_row_set_value(s_status_row, "未启动");
        ui_config_row_set_value(s_mode_row, "-");
        return;
    }
    ui_config_row_set_value(s_status_row, "运行中");
    ui_config_row_set_value(s_mode_row, led_mode_text(pod_fido_led_mode()));
}

static void refresh_timer_cb(lv_timer_t *t)
{
    (void)t;
    refresh();
}

static void keys_build(ui_page_t *page, void *arg)
{
    (void)arg;
    s_page = page;
    lv_obj_t *parent = ui_page_content(page);

    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_set_size(list, UI_SCREEN_W, UI_SCREEN_H - UI_HEADER_H);
    lv_obj_set_pos(list, 0, 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_radius(list, 0, 0);
    lv_obj_set_style_pad_left(list, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(list, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_top(list, 4, 0);
    lv_obj_set_style_pad_bottom(list, 16, 0);
    lv_obj_set_style_pad_row(list, UI_ROW_GAP, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);

    ui_section_label(list, "安全密钥");

    s_status_row = ui_config_row(list, "状态", "…", NULL);
    s_mode_row = ui_config_row(list, "指示灯", "…", NULL);
    ui_config_row(list, "协议", "CTAP 2.3 / CTAP 1 / U2F", NULL);
    ui_config_row(list, "接口", "USB HID (翻面插入)", NULL);

    if (s_refresh_timer != NULL) {
        lv_timer_delete(s_refresh_timer);
    }
    s_refresh_timer = lv_timer_create(refresh_timer_cb, 300, NULL);
    refresh();
}

static void keys_on_exit(ui_page_t *page)
{
    (void)page;
    if (s_refresh_timer != NULL) {
        lv_timer_delete(s_refresh_timer);
        s_refresh_timer = NULL;
    }
    s_page = NULL;
}

const ui_page_desc_t app_keys_page_desc = {
    .id = "keys",
    .title = "密钥",
    .build = keys_build,
    .on_exit = keys_on_exit,
};
