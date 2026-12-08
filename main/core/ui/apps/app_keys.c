/**
 * @file app_keys.c
 * @brief “密钥”应用页（Pico Keys / FIDO 状态显示 + 重启）
 *
 * 只依赖 core/api/pod.h。UP（用户确认）请求由全局提示 ui_fido_prompt
 * 在任何页面全屏接管（息屏时自动唤醒），本页只显示栈状态与指示灯语义。
 *
 * 提供「重启密钥栈」：假死/挂起时点一下，原地重启 FIDO 栈（强停卡工作线程、
 * 复位会话并软断开/重连 USB，等同拔插一次），不影响音乐与其它子系统。
 */
#include "core/ui/apps/app_keys.h"

#include "core/api/pod.h"
#include "core/ui/lvgl_port.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_toast.h"
#include "core/ui/ui_widget.h"
#include "core/utils/task_psram.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

static const char *TAG = "app_keys";

static ui_page_t *s_page;

static lv_obj_t *s_status_row;
static lv_obj_t *s_mode_row;
static lv_timer_t *s_refresh_timer;

/* 重启确认浮层（与 ui_input/ui_fido_prompt 相同：铺在 lv_layer_top）。 */
static lv_obj_t *s_confirm_root;
static volatile bool s_restarting;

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
    ui_config_row_set_value(s_status_row, s_restarting ? "重启中…" : "运行中");
    ui_config_row_set_value(s_mode_row, led_mode_text(pod_fido_led_mode()));
}

static void refresh_timer_cb(lv_timer_t *t)
{
    (void)t;
    refresh();
}

/* ---------------------------------------------------------------- */
/* 重启密钥栈：在 PSRAM 栈任务里跑（会 vTaskDelay/操作 USB，不在 LVGL 线程） */
/* ---------------------------------------------------------------- */

static void restart_task(void *arg)
{
    (void)arg;
    int ret = pod_fido_restart();
    s_restarting = false;

    if (lvgl_port_lock(0)) {
        ui_toast_show(ret == 0 ? "密钥栈已重启" : "重启失败");
        refresh();
        lvgl_port_unlock();
    }
    task_psram_exit();
}

static void confirm_overlay_close(void)
{
    if (!lvgl_port_lock(0)) {
        return;
    }
    if (s_confirm_root != NULL) {
        lv_obj_delete_async(s_confirm_root);
        s_confirm_root = NULL;
    }
    lvgl_port_unlock();
}

static void confirm_cancel_cb(lv_event_t *e)
{
    (void)e;
    confirm_overlay_close();
}

static void confirm_ok_cb(lv_event_t *e)
{
    (void)e;
    confirm_overlay_close();
    if (s_restarting || !pod_fido_is_started()) {
        return;
    }
    s_restarting = true;
    refresh();
    if (task_create_psram_stack(restart_task, "fido_restart", 8 * 1024, NULL,
                                3, NULL, 1) != pdPASS) {
        ESP_LOGE(TAG, "create restart task failed");
        s_restarting = false;
        ui_toast_show("重启失败");
        refresh();
    }
}

static void restart_row_cb(lv_event_t *e)
{
    (void)e;
    if (!pod_fido_is_started()) {
        ui_toast_show("密钥栈未启动");
        return;
    }
    if (!lvgl_port_lock(0)) {
        return;
    }
    if (s_confirm_root != NULL) {
        lvgl_port_unlock();
        return;
    }

    s_confirm_root = lv_obj_create(lv_layer_top());
    lv_obj_remove_flag(s_confirm_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_confirm_root, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_pos(s_confirm_root, 0, 0);
    lv_obj_set_style_bg_color(s_confirm_root, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_confirm_root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_confirm_root, 0, 0);
    lv_obj_set_style_radius(s_confirm_root, 0, 0);
    lv_obj_set_style_pad_all(s_confirm_root, 0, 0);
    lv_obj_add_flag(s_confirm_root, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *card = ui_card(s_confirm_root, UI_SCREEN_W - 2 * UI_PAGE_PAD_X, 260);
    lv_obj_center(card);

    lv_obj_t *tip = ui_label_wrap(card,
                                  "重启密钥栈？\n将断开 USB 并重新枚举，\n等同拔插一次密钥；密钥本身不受影响。",
                                  ui_font_body(), UI_COLOR_TEXT,
                                  UI_SCREEN_W - 4 * UI_PAGE_PAD_X);
    lv_obj_set_style_text_align(tip, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(tip, LV_ALIGN_TOP_MID, 0, 0);

    lv_obj_t *cancel = ui_button(card, "取消", 150, 72, confirm_cancel_cb);
    lv_obj_align(cancel, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_t *ok = ui_button(card, "重启", 150, 72, confirm_ok_cb);
    lv_obj_align(ok, LV_ALIGN_BOTTOM_RIGHT, 0, 0);

    lv_obj_move_foreground(s_confirm_root);
    lvgl_port_unlock();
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

    ui_section_label(list, "维护");
    ui_config_row(list, "重启密钥栈", "假死/已挂起时点此恢复", restart_row_cb);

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
    if (s_confirm_root != NULL) {
        lv_obj_delete_async(s_confirm_root);
        s_confirm_root = NULL;
    }
    s_page = NULL;
}

const ui_page_desc_t app_keys_page_desc = {
    .id = "keys",
    .title = "密钥",
    .build = keys_build,
    .on_exit = keys_on_exit,
};
