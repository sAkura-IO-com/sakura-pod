#include "core/ui/charge_ui.h"

#include <stdio.h>
#include <string.h>

#include "core/hardware/board_pins.h"
#include "core/hardware/display.h"
#include "core/hardware/power/axp2101.h"
#include "core/hardware/power/battery.h"
#include "core/hardware/power/boot_reason.h"
#include "core/storage/config_store.h"
#include "core/ui/lvgl_port.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_theme.h"
#include "core/utils/deep_worker.h"
#include "core/utils/fake_shutdown.h"
#include "core/utils/task_psram.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

static const char *TAG = "charge_ui";

#define CHG_POLL_MS             50u
#define CHG_UI_REFRESH_US       (1000 * 1000)
#define CHG_UNPLUG_GRACE_US     (1500 * 1000)
#define CHG_AUTO_SCREEN_OFF_US  (10 * 1000 * 1000)
#define CHG_BOOT_HOLD_US        (600 * 1000)
#define CHG_MON_STACK           4096u
#define CHG_MON_PRIO            4
#define CHG_MON_CORE            1

#define CHG_COLOR_ACTIVE  lv_color_hex(0xFFC000)
#define CHG_COLOR_FULL    lv_color_hex(0x30D158)

static lv_obj_t *s_arc;
static lv_obj_t *s_percent;
static lv_obj_t *s_status;
static lv_obj_t *s_care;

static volatile bool s_shutting_down;
static bool s_screen_off;
static int64_t s_last_activity_us;
static bool s_up_prev;
static int64_t s_up_press_us;
static int s_down_stable = 1;
static int s_down_debounce;
static bool s_monitor_started;

static uint8_t charge_brightness(void)
{
    const uint8_t b = config_store_get_brightness();
    return b < 128 ? 128 : b;
}

static void charge_ui_clear_screen(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(scr, 0, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
}

static lv_obj_t *charge_root_create(void)
{
    lv_obj_t *root = lv_obj_create(lv_screen_active());
    lv_obj_set_size(root, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_pos(root, 0, 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_radius(root, 0, 0);
    lv_obj_set_style_pad_all(root, 0, 0);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_CLICKABLE);
    return root;
}

/* 必须持 LVGL 锁 */
static void charge_ui_update(const battery_info_t *info)
{
    if (s_arc == NULL) {
        return;
    }

    if (s_care != NULL) {
        if (config_store_get_batt_care()) {
            lv_label_set_text(s_care, "电池健康保护：开启");
            lv_obj_clear_flag(s_care, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_care, LV_OBJ_FLAG_HIDDEN);
        }
    }

    if (info == NULL || info->percent == 0xFF) {
        lv_arc_set_value(s_arc, 0);
        lv_obj_set_style_arc_color(s_arc, lv_color_hex(UI_COLOR_TEXT_3),
                                   LV_PART_INDICATOR);
        lv_label_set_text(s_percent, "--%");
        lv_label_set_text(s_status, "电池信息不可用");
        lv_obj_set_style_text_color(s_status, lv_color_hex(UI_COLOR_TEXT_2), 0);
        return;
    }

    const bool care_stopped = battery_health_protection_is_stopped();
    lv_arc_set_value(s_arc, care_stopped ? 100 : info->percent);
    char buf[8];
    snprintf(buf, sizeof(buf), "%u%%", (unsigned)info->percent);
    lv_label_set_text(s_percent, buf);

    const bool full = care_stopped
                      || (info->charge_stage == AXP2101_CHG_DONE)
                      || (!info->charging && info->vbat_mv >= BATTERY_CARE_STOP_MV);
    lv_obj_set_style_arc_color(s_arc, full ? CHG_COLOR_FULL : CHG_COLOR_ACTIVE,
                               LV_PART_INDICATOR);
    lv_label_set_text(s_status,
                      care_stopped ? "充电已停止"
                                   : full ? "已充满"
                                          : info->charging ? "正在充电"
                                                           : "未在充电");
    lv_obj_set_style_text_color(
        s_status, full ? CHG_COLOR_FULL : lv_color_hex(UI_COLOR_TEXT), 0);
}

/* deep_worker 内部大栈执行：持锁息屏，保证 LVGL 任务没有持锁 */
static void charge_screen_off_do(void *arg)
{
    (void)arg;
    if (lvgl_port_lock(0)) {
        display_sleep_enter();
        lvgl_port_suspend();
        lvgl_port_unlock();
    }
}

static void charge_screen_on_do(void *arg)
{
    (void)arg;
    if (lvgl_port_lock(0)) {
        display_sleep_exit();
        lv_obj_invalidate(lv_scr_act());
        lv_refr_now(NULL);
        display_set_brightness(charge_brightness());
        lvgl_port_resume();
        lvgl_port_unlock();
    }
}

static void charge_screen_off(void)
{
    if (s_screen_off) {
        return;
    }
    s_screen_off = true;
    if (!deep_worker_call(charge_screen_off_do, NULL)) {
        ESP_LOGW(TAG, "deep_worker unavailable, screen off inline");
        charge_screen_off_do(NULL);
    }
    ESP_LOGI(TAG, "charge UI: screen off (10s no key)");
}

static void charge_screen_on(void)
{
    if (!s_screen_off) {
        s_last_activity_us = esp_timer_get_time();
        return;
    }
    s_screen_off = false;
    if (!deep_worker_call(charge_screen_on_do, NULL)) {
        ESP_LOGE(TAG, "deep_worker unavailable, cannot re-init display");
    }
    s_last_activity_us = esp_timer_get_time();
    ESP_LOGI(TAG, "charge UI: screen on");
}

static void charge_note_activity(void)
{
    s_last_activity_us = esp_timer_get_time();
}

static void charge_shutdown(void)
{
    if (s_shutting_down) {
        return;
    }
    s_shutting_down = true;
    if (s_screen_off) {
        charge_screen_on();
    }
    ESP_LOGW(TAG, "charger removed -> PMU shutdown");
    fake_shutdown_charger_unplugged();
}

static void charge_monitor_task(void *arg)
{
    (void)arg;
    const int64_t start_us = esp_timer_get_time();
    int64_t last_ui_us = 0;
    int64_t last_care_us = 0;
    int battery_div = 0;
    bool info_ok = false;
    battery_info_t info;
    memset(&info, 0, sizeof(info));
    s_last_activity_us = start_us;

    const gpio_config_t key_cfg = {
        .pin_bit_mask = 1ULL << BOARD_BUTTON_DOWN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&key_cfg) != ESP_OK) {
        ESP_LOGW(TAG, "GPIO%d config failed (down key cannot wake screen)",
                 BOARD_BUTTON_DOWN);
    }

    for (;;) {
        const int64_t now = esp_timer_get_time();

        if (battery_div == 0) {
            info_ok = (battery_read_info(&info) == ESP_OK);
        }
        if (++battery_div >= 4) {
            battery_div = 0;
        }


        if (now - last_care_us >= (int64_t)CHG_UI_REFRESH_US) {
            last_care_us = now;
            battery_health_protection_tick();
        }

        /* 上键：按下沿亮屏；按住 0.6s 回正常系统（PMU IRQLEVEL 最短 1s，只能固件计时） */
        const bool up_pressed = axp2101_is_power_key_pressed();
        if (up_pressed) {
            if (!s_up_prev) {
                s_up_press_us = now;
                charge_note_activity();
                if (s_screen_off) {
                    charge_screen_on();
                }
            } else if (now - s_up_press_us >= CHG_BOOT_HOLD_US) {
                ESP_LOGW(TAG, "power key held 0.6s -> restart to normal system");
                vTaskDelay(pdMS_TO_TICKS(50));
                esp_restart();
            }
        }
        s_up_prev = up_pressed;

        const int down_raw = (gpio_get_level(BOARD_BUTTON_DOWN) == 0) ? 0 : 1;
        if (down_raw != s_down_stable) {
            if (++s_down_debounce >= 2) {
                s_down_stable = down_raw;
                s_down_debounce = 0;
                if (down_raw == 0) {
                    charge_note_activity();
                    if (s_screen_off) {
                        charge_screen_on();
                    }
                }
            }
        } else {
            s_down_debounce = 0;
        }

        if (!s_shutting_down && !s_screen_off
                && (now - s_last_activity_us) >= CHG_AUTO_SCREEN_OFF_US) {
            charge_screen_off();
        }

        if (!s_shutting_down && !s_screen_off && info_ok
                && (now - last_ui_us) >= (int64_t)CHG_UI_REFRESH_US) {
            last_ui_us = now;
            if (lvgl_port_lock(1000)) {
                charge_ui_update(&info);
                lvgl_port_unlock();
            }
        }

        if (!s_shutting_down && info_ok && !info.vbus_present
                && (now - start_us) >= (int64_t)CHG_UNPLUG_GRACE_US) {
            charge_shutdown();
        }

        vTaskDelay(pdMS_TO_TICKS(CHG_POLL_MS));
    }
}

bool charge_ui_boot_requested(void)
{
    return boot_reason_is_charger_boot() || boot_reason_charge_ui_requested();
}

void charge_ui_start(void)
{
    s_shutting_down = false;
    s_screen_off = false;
    s_up_prev = false;
    s_down_stable = 1;
    s_down_debounce = 0;
    s_last_activity_us = esp_timer_get_time();

    if (lvgl_port_lock(0)) {
        charge_ui_clear_screen();
        lv_obj_t *root = charge_root_create();

        s_arc = lv_arc_create(root);
        lv_obj_set_size(s_arc, 330, 330);
        lv_obj_center(s_arc);
        lv_obj_remove_flag(s_arc, LV_OBJ_FLAG_CLICKABLE);
        lv_arc_set_rotation(s_arc, 270);
        lv_arc_set_bg_angles(s_arc, 0, 360);
        lv_arc_set_range(s_arc, 0, 100);
        lv_arc_set_value(s_arc, 0);
        lv_obj_set_style_arc_width(s_arc, 22, LV_PART_MAIN);
        lv_obj_set_style_arc_width(s_arc, 22, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(s_arc, lv_color_hex(UI_COLOR_SURFACE_2),
                                   LV_PART_MAIN);
        lv_obj_set_style_arc_color(s_arc, CHG_COLOR_ACTIVE, LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(s_arc, true, LV_PART_MAIN);
        lv_obj_set_style_arc_rounded(s_arc, true, LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(s_arc, 0, LV_PART_KNOB);
        lv_obj_set_style_border_width(s_arc, 0, LV_PART_KNOB);
        lv_obj_set_style_pad_all(s_arc, 0, LV_PART_KNOB);

        s_percent = lv_label_create(root);
        lv_label_set_text(s_percent, "--%");
        lv_obj_set_style_text_font(s_percent, &lv_font_montserrat_48, 0);
        lv_obj_set_style_text_color(s_percent, lv_color_hex(UI_COLOR_TEXT), 0);
        lv_obj_align(s_percent, LV_ALIGN_CENTER, 0, -18);

        s_status = lv_label_create(root);
        lv_label_set_text(s_status, "正在充电");
        lv_obj_set_style_text_font(s_status, ui_font_body(), 0);
        lv_obj_set_style_text_color(s_status, lv_color_hex(UI_COLOR_TEXT), 0);
        lv_obj_align(s_status, LV_ALIGN_CENTER, 0, 54);

        s_care = lv_label_create(root);
        lv_obj_set_style_text_font(s_care, ui_font_caption(), 0);
        lv_obj_set_style_text_color(s_care, lv_color_hex(UI_COLOR_TEXT_2), 0);
        lv_obj_align(s_care, LV_ALIGN_BOTTOM_MID, 0, -24);
        if (!config_store_get_batt_care()) {
            lv_obj_add_flag(s_care, LV_OBJ_FLAG_HIDDEN);
        }

        battery_info_t info;
        charge_ui_update((battery_read_info(&info) == ESP_OK) ? &info : NULL);
        lv_refr_now(NULL);
        display_set_brightness(charge_brightness());
        lvgl_port_unlock();
    } else {
        ESP_LOGE(TAG, "LVGL lock timeout, charge UI not built");
    }

    if (!s_monitor_started) {
        if (task_create_psram_stack(charge_monitor_task, "chg_mon", CHG_MON_STACK,
                                    NULL, CHG_MON_PRIO, NULL, CHG_MON_CORE) != pdPASS) {
            ESP_LOGE(TAG, "create charge monitor task failed; unplug shutdown disabled");
        } else {
            s_monitor_started = true;
            ESP_LOGW(TAG, "charge-only UI shown (unplug -> PMU off, hold 0.6s -> restart)");
        }
    }
}

bool charge_ui_low_battery_boot(bool *charger_plugged)
{
    if (charger_plugged != NULL) {
        *charger_plugged = false;
    }
    battery_info_t info;
    if (battery_read_info(&info) != ESP_OK || info.percent == 0xFF) {
        return false;
    }
    if (info.vbus_present || info.percent > 2) {
        return false;
    }

    ESP_LOGW(TAG, "battery %u%% at boot -> low battery guard", (unsigned)info.percent);
    if (lvgl_port_lock(0)) {
        charge_ui_clear_screen();
        lv_obj_t *root = charge_root_create();
        lv_obj_t *icon = lv_label_create(root);
        lv_label_set_text(icon, LV_SYMBOL_BATTERY_EMPTY);
        lv_obj_set_style_text_font(icon, ui_font_title(), 0);
        lv_obj_set_style_text_color(icon, lv_color_hex(UI_COLOR_DANGER), 0);
        lv_obj_align(icon, LV_ALIGN_CENTER, 0, -40);

        lv_obj_t *msg = lv_label_create(root);
        lv_label_set_text(msg, "电量过低，请充电");
        lv_obj_set_style_text_font(msg, ui_font_body(), 0);
        lv_obj_set_style_text_color(msg, lv_color_hex(UI_COLOR_TEXT), 0);
        lv_obj_align(msg, LV_ALIGN_CENTER, 0, 60);

        lv_refr_now(NULL);
        display_set_brightness(charge_brightness());
        lvgl_port_unlock();
    }

    for (int waited = 0; waited < 5000; waited += 200) {
        vTaskDelay(pdMS_TO_TICKS(200));
        if (battery_read_info(&info) == ESP_OK && info.vbus_present) {
            if (charger_plugged != NULL) {
                *charger_plugged = true;
            }
            return true;
        }
    }

    ESP_LOGW(TAG, "still no charger after 5s -> PMU power off");
    axp2101_power_off();
    vTaskDelay(pdMS_TO_TICKS(2500));
    return true;
}
