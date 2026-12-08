/**
 * @file ui_fido_prompt.c
 * @brief FIDO 用户确认(UP)的全局全屏提示实现
 *
 * 轮询任务（PSRAM 栈）每 200ms 检查 pod_fido_up_pending()：
 *  - 出现请求：息屏先 power_service_screen_on() 唤醒，然后在 lv_layer_top()
 *    上建全屏确认框，并 power_service_set_hold_awake(true) 防止自动息屏；
 *  - 请求结束（确认/超时/取消）：异步删除确认框并解除保持亮屏。
 *
 * 所有 LVGL 操作都在 lvgl_port_lock() 内；唤醒调用在锁外，避免与
 * deep_worker 里的 lvgl_port_lock() 互锁。
 */
#include "core/ui/ui_fido_prompt.h"

#include "core/api/pod.h"
#include "core/ui/lvgl_port.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"
#include "core/utils/power_service.h"
#include "core/utils/task_psram.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

static const char *TAG = "fido_prompt";

#define FIDO_POLL_MS 200

static bool s_started;
static lv_obj_t *s_root;
static bool s_shown;

static void prompt_confirm_click(lv_event_t *e)
{
    (void)e;
    pod_fido_confirm();
}

static void prompt_show(void)
{
    if (!lvgl_port_lock(0)) {
        return;
    }
    if (s_root == NULL) {
        s_root = lv_obj_create(lv_layer_top());
        lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(s_root, UI_SCREEN_W, UI_SCREEN_H);
        lv_obj_set_pos(s_root, 0, 0);
        lv_obj_set_style_bg_color(s_root, lv_color_hex(UI_COLOR_BG), 0);
        lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(s_root, 0, 0);
        lv_obj_set_style_radius(s_root, 0, 0);
        lv_obj_set_style_pad_all(s_root, 0, 0);

        lv_obj_t *card = ui_card(s_root, UI_SCREEN_W - 2 * UI_PAGE_PAD_X, 220);
        lv_obj_center(card);

        lv_obj_t *tip = ui_label_wrap(card, "安全密钥请求确认操作",
                                      ui_font_title(), UI_COLOR_TEXT,
                                      UI_SCREEN_W - 4 * UI_PAGE_PAD_X);
        lv_obj_set_style_text_align(tip, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(tip, LV_ALIGN_TOP_MID, 0, 4);

        lv_obj_t *btn = ui_button(card, "触摸以确认", 240, 72,
                                  prompt_confirm_click);
        lv_obj_align(btn, LV_ALIGN_BOTTOM_MID, 0, -4);
    }
    lv_obj_move_foreground(s_root);
    lvgl_port_unlock();
}

static void prompt_hide(void)
{
    if (!lvgl_port_lock(0)) {
        return;
    }
    if (s_root != NULL) {
        lv_obj_delete_async(s_root);
        s_root = NULL;
    }
    lvgl_port_unlock();
}

static void fido_prompt_task(void *arg)
{
    (void)arg;
    for (;;) {
        const bool pending = pod_fido_up_pending();
        if (pending && !s_shown) {
            /* 先暂停自动息屏，再唤醒：避免唤醒后守护任务按旧计时立刻又息屏。 */
            power_service_set_hold_awake(true);
            if (power_service_is_screen_off()) {
                ESP_LOGI(TAG, "UP request: waking screen");
                power_service_screen_on();
            }
            prompt_show();
            s_shown = true;
        } else if (!pending && s_shown) {
            prompt_hide();
            power_service_set_hold_awake(false);
            s_shown = false;
        }
        vTaskDelay(pdMS_TO_TICKS(FIDO_POLL_MS));
    }
}

void ui_fido_prompt_start(void)
{
    if (s_started) {
        return;
    }
    if (task_create_psram_stack(fido_prompt_task, "fido_prompt", 4096, NULL, 4,
                                NULL, 1) != pdPASS) {
        ESP_LOGE(TAG, "create fido prompt task failed");
        return;
    }
    s_started = true;
    ESP_LOGI(TAG, "FIDO prompt watcher started");
}
