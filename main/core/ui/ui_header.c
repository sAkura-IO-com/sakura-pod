/**
 * @file ui_header.c
 * @brief 统一页面标题栏实现（左上页面名，右上 WiFi/电量/时间）
 */
#include "core/ui/ui_header.h"

#include <stdio.h>
#include <string.h>

#include "core/api/pod_power.h"
#include "core/api/pod_time.h"
#include "core/net/net_infra.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"

typedef struct {
    lv_obj_t *time;
    lv_obj_t *wifi;
    lv_obj_t *batt;
    lv_timer_t *timer;
} header_ctx_t;

static void time_tick_cb(lv_timer_t *t)
{
    header_ctx_t *ctx = (header_ctx_t *)lv_timer_get_user_data(t);
    if (ctx == NULL) {
        return;
    }

    /* 时间 */
    pod_time_t now;
    char buf[16];
    if (pod_time_get(&now)) {
        snprintf(buf, sizeof(buf), "%02u:%02u", now.hour, now.minute);
    } else {
        snprintf(buf, sizeof(buf), "--:--");
    }
    if (strcmp(lv_label_get_text(ctx->time), buf) != 0) {
        lv_label_set_text(ctx->time, buf);
    }

    /* WiFi：未连接时不显示图标 */
    net_status_t net;
    net_infra_get_status(&net);
    const char *wifi_txt = net.wifi_connected ? LV_SYMBOL_WIFI : "";
    if (strcmp(lv_label_get_text(ctx->wifi), wifi_txt) != 0) {
        lv_label_set_text(ctx->wifi, wifi_txt);
    }

    /* 电量：图标 + 百分比，过低用警示色 */
    pod_battery_t bat;
    char bbuf[24];
    uint32_t bcol = UI_COLOR_TEXT_2;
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
        snprintf(bbuf, sizeof(bbuf), "%s %u%%", icon, (unsigned)bat.percent);
        if (bat.percent <= 10) {
            bcol = UI_COLOR_DANGER;
        } else if (bat.percent <= 20) {
            bcol = UI_COLOR_WARN;
        }
    } else {
        snprintf(bbuf, sizeof(bbuf), "%s --%%", LV_SYMBOL_BATTERY_EMPTY);
    }
    if (strcmp(lv_label_get_text(ctx->batt), bbuf) != 0) {
        lv_label_set_text(ctx->batt, bbuf);
        lv_obj_set_style_text_color(ctx->batt, lv_color_hex(bcol), 0);
    }
}

static void header_delete_cb(lv_event_t *e)
{
    lv_obj_t *header = (lv_obj_t *)lv_event_get_target(e);
    header_ctx_t *ctx = (header_ctx_t *)lv_obj_get_user_data(header);
    if (ctx != NULL) {
        if (ctx->timer != NULL) {
            lv_timer_delete(ctx->timer);
        }
        lv_free(ctx);
        lv_obj_set_user_data(header, NULL);
    }
}

lv_obj_t *ui_header_create(lv_obj_t *parent, const char *title)
{
    lv_obj_t *header = lv_obj_create(parent);
    lv_obj_remove_flag(header, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(header, UI_SCREEN_W, UI_HEADER_H);
    lv_obj_set_pos(header, 0, 0);
    lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(header, 0, 0);
    lv_obj_set_style_radius(header, 0, 0);
    lv_obj_set_style_pad_all(header, 0, 0);

    lv_obj_t *title_label = ui_label(header, title != NULL ? title : "",
                                     ui_font_title(), UI_COLOR_TEXT);
    lv_obj_set_width(title_label, 236);
    lv_label_set_long_mode(title_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_align(title_label, LV_ALIGN_LEFT_MID, UI_PAGE_PAD_X, 0);

    /* 右侧状态区（从右往左）：电量 → WiFi → 时间 */
    lv_obj_t *batt = ui_label(header, "", &lv_font_montserrat_20,
                              UI_COLOR_TEXT_2);
    lv_obj_align(batt, LV_ALIGN_RIGHT_MID, -UI_PAGE_PAD_X, 0);

    lv_obj_t *wifi = ui_label(header, "", &lv_font_montserrat_20,
                              UI_COLOR_TEXT_2);
    lv_obj_align(wifi, LV_ALIGN_RIGHT_MID, -108, 0);

    lv_obj_t *time_label = ui_label(header, "--:--", ui_font_title(),
                                    UI_COLOR_TEXT);
    lv_obj_align(time_label, LV_ALIGN_RIGHT_MID, -146, 0);

    header_ctx_t *ctx = (header_ctx_t *)lv_malloc_zeroed(sizeof(header_ctx_t));
    if (ctx != NULL) {
        ctx->time = time_label;
        ctx->wifi = wifi;
        ctx->batt = batt;
        ctx->timer = lv_timer_create(time_tick_cb, 1000, ctx);
        lv_obj_set_user_data(header, ctx);
        lv_obj_add_event_cb(header, header_delete_cb, LV_EVENT_DELETE, NULL);
        time_tick_cb(ctx->timer);
    }
    return header;
}

void ui_header_set_title_font(lv_obj_t *header, const lv_font_t *font)
{
    if (header == NULL || font == NULL) return;
    lv_obj_t *label = lv_obj_get_child(header, 0);
    if (label != NULL) {
        lv_obj_set_style_text_font(label, font, 0);
    }
}

void ui_header_set_title(lv_obj_t *header, const char *title)
{
    if (header == NULL) {
        return;
    }
    lv_obj_t *label = lv_obj_get_child(header, 0);
    const char *txt = title != NULL ? title : "";
    if (label != NULL && strcmp(lv_label_get_text(label), txt) != 0) {
        lv_label_set_text(label, txt);
    }
}
