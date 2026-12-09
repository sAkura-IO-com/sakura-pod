/**
 * @file app_screen.c
 * @brief 副屏 App：把整块屏幕借给 Windows 当 USB 扩展屏
 *
 * 交互：
 *  - 进入本页点「启动副屏」→ 挂起 LVGL、暂停音乐、禁止自动息屏，
 *    USB 改成显示器设备，视频流独占面板；
 *  - 运行中按上键退出 → 恢复 LVGL / 自动息屏 / 睡眠定时，USB 还给 FIDO。
 */
#include "core/ui/apps/app_screen.h"

#include <stdatomic.h>

#include "core/api/pod.h"
#include "core/hardware/display.h"
#include "core/hardware/uext/uext_screen.h"
#include "core/ui/lvgl_port.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_toast.h"
#include "core/ui/ui_widget.h"
#include "core/utils/power_service.h"
#include "core/utils/sleep_timer.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "app_screen";

static atomic_bool s_starting;

static void screen_session_task(void *arg)
{
    (void)arg;

    /* 睡眠定时在副屏期间暂停，退出后按剩余时间恢复 */
    const bool had_sleep_timer = sleep_timer_is_active();
    const uint32_t sleep_remain_min =
        had_sleep_timer ? (sleep_timer_get_remaining_s() + 59) / 60 : 0;
    if (had_sleep_timer) {
        sleep_timer_set(0);
    }

    /* 视频流独占屏幕：暂停播放、禁止无操作自动息屏 */
    pod_audio_pause();
    power_service_set_hold_awake(true);

    lvgl_port_suspend();
    if (!lvgl_port_is_suspended()) {
        ESP_LOGE(TAG, "suspend LVGL failed, abort secondary screen");
        power_service_set_hold_awake(false);
        if (had_sleep_timer) {
            sleep_timer_set(sleep_remain_min);
        }
        if (lvgl_port_lock(1000)) {
            ui_toast_show("副屏启动失败：屏幕忙");
            lvgl_port_unlock();
        }
        atomic_store(&s_starting, false);
        vTaskDelete(NULL);
        return;
    }

    /* 等可能在途的 LVGL 刷屏 DMA 收尾（一帧最长 ~21ms）再切 panel 回调 */
    vTaskDelay(pdMS_TO_TICKS(40));

    esp_err_t err = uext_screen_run();

    /* 面板回调还给 LVGL，并整屏重绘（面板 RAM 里现在还是视频帧） */
    display_release_raw_cb();
    lvgl_port_resume();
    if (lvgl_port_lock(1000)) {
        lv_obj_invalidate(lv_screen_active());
        lv_refr_now(NULL);
        ui_toast_show(err == ESP_OK ? "副屏已退出" : "副屏启动失败");
        lvgl_port_unlock();
    }

    if (had_sleep_timer) {
        sleep_timer_set(sleep_remain_min);
    }
    power_service_set_hold_awake(false);
    atomic_store(&s_starting, false);
    vTaskDelete(NULL);
}

static void start_cb(lv_event_t *e)
{
    (void)e;
    bool expected = false;
    if (!atomic_compare_exchange_strong(&s_starting, &expected, true)) {
        return;
    }
    if (uext_screen_is_active()) {
        atomic_store(&s_starting, false);
        return;
    }
    if (xTaskCreatePinnedToCore(screen_session_task, "uext_sess", 12288, NULL, 6,
                                NULL, 1) != pdPASS) {
        atomic_store(&s_starting, false);
        ui_toast_show("内存不足，无法启动副屏");
        return;
    }
    ui_toast_show("正在切换为副屏…");
}

static void screen_build(ui_page_t *page, void *arg)
{
    (void)arg;
    lv_obj_t *parent = ui_page_content(page);

    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(box, UI_SCREEN_W, UI_SCREEN_H - UI_HEADER_H);
    lv_obj_set_pos(box, 0, 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_radius(box, 0, 0);
    lv_obj_set_style_pad_left(box, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(box, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_top(box, 18, 0);
    lv_obj_set_style_pad_row(box, 18, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    lv_obj_t *card = ui_card(box, UI_SCREEN_W - 2 * UI_PAGE_PAD_X, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(card, 20, 0);
    lv_obj_set_style_pad_row(card, 12, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    ui_label_wrap(card, "把 USB-C 翻面插入电脑（走 OTG 方向）", ui_font_body(),
                  UI_COLOR_TEXT, UI_SCREEN_W - 2 * UI_PAGE_PAD_X - 40);
    ui_label_wrap(card, "电脑会多出一块 480×480 扩展屏，请选择「扩展这些显示器」",
                  ui_font_body(), UI_COLOR_TEXT_2,
                  UI_SCREEN_W - 2 * UI_PAGE_PAD_X - 40);
    ui_label_wrap(card, "运行期间屏幕由视频流独占，按上键退出", ui_font_body(),
                  UI_COLOR_TEXT_2, UI_SCREEN_W - 2 * UI_PAGE_PAD_X - 40);

    ui_button(box, "启动副屏", 260, 72, start_cb);
}

const ui_page_desc_t app_screen_page_desc = {
    .id = "screen",
    .title = "副屏",
    .build = screen_build,
};
