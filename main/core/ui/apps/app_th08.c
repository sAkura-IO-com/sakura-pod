/**
 * @file app_th08.c
 * @brief TH08 永夜抄启动页
 */
#include "core/ui/apps/app_th08.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "core/api/pod.h"
#include "core/ui/lvgl_port.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_toast.h"
#include "core/ui/ui_widget.h"
#include "core/utils/task_psram.h"
#include "danmaku.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "app_th08";

static atomic_bool s_running;
static lv_obj_t *s_status;
static lv_obj_t *s_start_btn;

static void refresh_status(void)
{
    char reason[160] = {0};
    const bool ready = danmaku_data_available(reason, sizeof(reason));
    if (s_status != NULL) {
        lv_label_set_text(s_status, ready ? "数据就绪，点击开始" : reason);
        lv_obj_set_style_text_color(
            s_status, lv_color_hex(ready ? 0xA0A0A0 : 0xEF4444), 0);
    }
    if (s_start_btn != NULL) {
        if (ready) {
            lv_obj_remove_state(s_start_btn, LV_STATE_DISABLED);
        } else {
            lv_obj_add_state(s_start_btn, LV_STATE_DISABLED);
        }
    }
}

static void session_task(void *arg)
{
    (void)arg;
    const bool ok = danmaku_session_run();
    if (lvgl_port_lock(1000)) {
        if (ok) {
            ui_toast_show("TH08 已退出");
        } else {
            const char *error = danmaku_last_error();
            ui_toast_show(error != NULL && error[0] ? error : "TH08 启动失败");
        }
        refresh_status();
        lvgl_port_unlock();
    }
    atomic_store(&s_running, false);
    task_psram_exit();
}

static void start_cb(lv_event_t *e)
{
    (void)e;
    bool expected = false;
    if (!atomic_compare_exchange_strong(&s_running, &expected, true)) {
        return;
    }
    char reason[160] = {0};
    if (!danmaku_data_available(reason, sizeof(reason))) {
        atomic_store(&s_running, false);
        ui_toast_show(reason);
        return;
    }
    if (task_create_psram_stack(session_task, "th08_game", 512 * 1024, NULL, 6,
                                NULL, 0) != pdPASS) {
        atomic_store(&s_running, false);
        ui_toast_show("内存不足，无法启动 TH08");
        return;
    }
    ESP_LOGI(TAG, "TH08 session task started");
}

static void th08_build(ui_page_t *page, void *arg)
{
    (void)arg;
    lv_obj_t *parent = ui_page_content(page);

    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(box, UI_SCREEN_W - 2 * UI_PAGE_PAD_X,
                    UI_SCREEN_H - UI_HEADER_H - 24);
    lv_obj_set_pos(box, UI_PAGE_PAD_X, 8);
    lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_radius(box, 0, 0);
    lv_obj_set_style_pad_all(box, 0, 0);
    lv_obj_set_style_pad_row(box, 16, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    lv_obj_t *title = ui_label(box, "東方永夜抄", ui_font_title(),
                               UI_COLOR_TEXT);
    lv_obj_set_style_pad_top(title, 24, 0);
    ui_label(box, "TH08 · 全新弹幕引擎 30-60FPS", ui_font_caption(),
             UI_COLOR_TEXT_2);

    lv_obj_t *cover = ui_icon_circle(box, LV_SYMBOL_PLAY, 150, 0xEF4444,
                                     0xF59E0B, ui_font_title());
    lv_obj_set_style_pad_top(cover, 12, 0);
    lv_obj_set_style_pad_bottom(cover, 12, 0);

    s_status = ui_label_wrap(box, "", ui_font_caption(), UI_COLOR_TEXT_2,
                             UI_SCREEN_W - 2 * UI_PAGE_PAD_X - 32);
    lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_CENTER, 0);

    s_start_btn = ui_button(box, "开始游戏", 260, 72, start_cb);
    lv_obj_set_style_pad_top(s_start_btn, 8, 0);

    lv_obj_t *hint = ui_label_wrap(
        box,
        "触控：任意位置拖动移动，自动射击。\n"
        "右下 SLOW 切换低速，左下 BOMB 放炸弹，右上角暂停。\n"
        "资源包放在 /sdcard/th08/game_pack.bin。",
        ui_font_caption(), UI_COLOR_TEXT_3,
        UI_SCREEN_W - 2 * UI_PAGE_PAD_X - 32);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_top(hint, 10, 0);

    refresh_status();
}

static void th08_on_enter(ui_page_t *page)
{
    (void)page;
    refresh_status();
}

const ui_page_desc_t app_th08_page_desc = {
    .id = "th08",
    .title = "TH08",
    .build = th08_build,
    .on_enter = th08_on_enter,
};
