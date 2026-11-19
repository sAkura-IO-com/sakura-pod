/**
 * @file ui_status_bar.c
 * @brief 顶部状态栏实现
 */
#include "core/ui/ui_status_bar.h"

#include <stdio.h>
#include <string.h>

#include "core/api/pod_power.h"
#include "core/api/pod_time.h"
#include "core/storage/config_store.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_page.h"
#include "core/ui/ui_shell.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_toast.h"
#include "core/ui/ui_widget.h"
#include "esp_log.h"

static const char *TAG = "status_bar";

#define BAR_H          46
#define BAR_PAD_X      20
#define VOLUME_FLASH_MS 3000

static lv_obj_t *s_time;
static lv_obj_t *s_title;
static lv_obj_t *s_batt;
static uint32_t s_flash_until;
static char s_last_time[16];
static char s_last_title[48];
static char s_last_batt[32];
static bool s_low_notified;

static void set_time_text(const char *text)
{
    if (strcmp(s_last_time, text) != 0) {
        lv_label_set_text(s_time, text);
        snprintf(s_last_time, sizeof(s_last_time), "%s", text);
    }
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;

    /* 时间 */
    pod_time_t now;
    if (lv_tick_get() < s_flash_until) {
        /* 音量浮层期间保持显示 */
    } else if (pod_time_get(&now)) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%02u:%02u", now.hour, now.minute);
        set_time_text(buf);
    } else {
        set_time_text("--:--");
    }

    /* 标题 */
    const char *title = ui_page_current_title();
    if (title == NULL) {
        title = "SakuraPod";
    }
    if (strcmp(s_last_title, title) != 0) {
        lv_label_set_text(s_title, title);
        snprintf(s_last_title, sizeof(s_last_title), "%s", title);
    }

    /* 电量 */
    pod_battery_t bat;
    char buf[32];
    uint32_t color = UI_COLOR_TEXT_2;
    if (pod_power_battery(&bat) && bat.percent != 0xFF) {
        const char *icon;
        if (bat.charging) {
            icon = LV_SYMBOL_CHARGE;
        } else if (bat.percent >= 90) {
            icon = LV_SYMBOL_BATTERY_FULL;
        } else if (bat.percent >= 60) {
            icon = LV_SYMBOL_BATTERY_3;
        } else if (bat.percent >= 40) {
            icon = LV_SYMBOL_BATTERY_2;
        } else if (bat.percent >= 20) {
            icon = LV_SYMBOL_BATTERY_1;
        } else {
            icon = LV_SYMBOL_BATTERY_EMPTY;
        }
        snprintf(buf, sizeof(buf), "%s %u%%", icon, (unsigned)bat.percent);
        if (bat.percent <= 10) {
            color = UI_COLOR_DANGER;
        } else if (bat.percent <= 20) {
            color = UI_COLOR_WARN;
        }
        if (bat.charging || bat.percent > 20) {
            s_low_notified = false;
        } else {
#if CONFIG_POD_LOW_BATT_PERCENT
            const uint8_t low = CONFIG_POD_LOW_BATT_PERCENT;
#else
            const uint8_t low = 15;
#endif
            if (bat.percent <= low && !s_low_notified) {
                s_low_notified = true;
                ui_toast_show("电量低，请充电");
            }
        }
    } else {
        snprintf(buf, sizeof(buf), "%s --%%", LV_SYMBOL_BATTERY_EMPTY);
    }
    if (strcmp(s_last_batt, buf) != 0) {
        lv_label_set_text(s_batt, buf);
        lv_obj_set_style_text_color(s_batt, lv_color_hex(color), 0);
        snprintf(s_last_batt, sizeof(s_last_batt), "%s", buf);
    }
}

void ui_status_bar_create(lv_obj_t *parent)
{
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(bar, UI_SCREEN_W, BAR_H);
    lv_obj_set_pos(bar, 0, 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_radius(bar, 0, 0);
    lv_obj_set_style_pad_left(bar, BAR_PAD_X, 0);
    lv_obj_set_style_pad_right(bar, BAR_PAD_X, 0);
    lv_obj_set_style_pad_top(bar, 6, 0);
    lv_obj_set_style_pad_bottom(bar, 0, 0);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_time = ui_label(bar, "--:--", ui_font_caption(), UI_COLOR_TEXT);
    s_title = ui_label(bar, "SakuraPod", ui_font_caption(), UI_COLOR_TEXT_2);
    s_batt = ui_label(bar, LV_SYMBOL_BATTERY_EMPTY " --%",
                      ui_font_caption(), UI_COLOR_TEXT_2);
    s_last_time[0] = '\0';
    s_last_title[0] = '\0';
    s_last_batt[0] = '\0';

    ui_shell_bind_control_center_trigger(bar);

    lv_timer_create(tick_cb, 1000, NULL);
    tick_cb(NULL);
    ESP_LOGI(TAG, "status bar ready");
}

void ui_status_bar_flash_volume(uint8_t level)
{
    if (s_time == NULL) {
        /* 音乐首页没有全局状态栏：用短 toast 代替音量浮层 */
        char msg[32];
        if (level == 0) snprintf(msg, sizeof(msg), "%s 静音", LV_SYMBOL_MUTE);
        else snprintf(msg, sizeof(msg), "%s %u", LV_SYMBOL_VOLUME_MID,
                      (unsigned)level);
        ESP_LOGI(TAG, "volume toast: %s", msg);
        ui_toast_show_ms(msg, 1200);
        return;
    }
    char buf[16];
    if (level == 0) {
        snprintf(buf, sizeof(buf), "%s 静音", LV_SYMBOL_MUTE);
    } else {
        snprintf(buf, sizeof(buf), "%s %u", LV_SYMBOL_VOLUME_MID,
                 (unsigned)level);
    }
    lv_label_set_text(s_time, buf);
    snprintf(s_last_time, sizeof(s_last_time), "%s", buf);
    s_flash_until = lv_tick_get() + VOLUME_FLASH_MS;
}
