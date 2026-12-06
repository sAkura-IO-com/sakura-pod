/**
 * @file ui_top_bar.c
 * @brief 新版全局顶部状态栏实现（Figma 4:153）
 */
#include "core/ui/ui_top_bar.h"

#include <stdio.h>
#include <string.h>

#include "core/api/pod_power.h"
#include "core/api/pod_time.h"
#include "core/net/net_infra.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_gesture.h"
#include "core/ui/ui_shell.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"

typedef struct {
    lv_obj_t *time_lbl;
    lv_obj_t *wifi_lbl;
    lv_obj_t *batt_lbl;
    lv_timer_t *timer;
} top_bar_ctx_t;

static void top_bar_tick(lv_timer_t *t)
{
    top_bar_ctx_t *ctx = (top_bar_ctx_t *)lv_timer_get_user_data(t);
    if (ctx == NULL) {
        return;
    }

    pod_time_t now;
    char tbuf[12];
    if (pod_time_get(&now)) {
        snprintf(tbuf, sizeof(tbuf), "%02u:%02u", now.hour, now.minute);
    } else {
        snprintf(tbuf, sizeof(tbuf), "--:--");
    }
    if (strcmp(lv_label_get_text(ctx->time_lbl), tbuf) != 0) {
        lv_label_set_text(ctx->time_lbl, tbuf);
    }

    net_status_t net;
    net_infra_get_status(&net);
    const char *wifi_txt = net.wifi_connected ? LV_SYMBOL_WIFI : "";
    if (strcmp(lv_label_get_text(ctx->wifi_lbl), wifi_txt) != 0) {
        lv_label_set_text(ctx->wifi_lbl, wifi_txt);
    }

    pod_battery_t bat;
    char bbuf[20];
    uint32_t bcol = 0xFFFFFF;
    if (pod_power_battery(&bat) && bat.percent != 0xFF) {
        const char *icon = LV_SYMBOL_BATTERY_FULL;
        if (bat.charging) {
            icon = LV_SYMBOL_CHARGE;
        } else if (bat.percent >= 80) {
            icon = LV_SYMBOL_BATTERY_FULL;
        } else if (bat.percent >= 55) {
            icon = LV_SYMBOL_BATTERY_3;
        } else if (bat.percent >= 35) {
            icon = LV_SYMBOL_BATTERY_2;
        } else if (bat.percent >= 15) {
            icon = LV_SYMBOL_BATTERY_1;
        } else {
            icon = LV_SYMBOL_BATTERY_EMPTY;
            bcol = UI_COLOR_DANGER;
        }
        snprintf(bbuf, sizeof(bbuf), "%s", icon);
    } else {
        snprintf(bbuf, sizeof(bbuf), "%s", LV_SYMBOL_BATTERY_FULL);
    }
    if (strcmp(lv_label_get_text(ctx->batt_lbl), bbuf) != 0) {
        lv_label_set_text(ctx->batt_lbl, bbuf);
    }
    lv_color_t want_col = lv_color_hex(bcol);
    if (!lv_color_eq(lv_obj_get_style_text_color(ctx->batt_lbl, 0), want_col)) {
        lv_obj_set_style_text_color(ctx->batt_lbl, want_col, 0);
    }
}

static void top_bar_delete_cb(lv_event_t *e)
{
    lv_obj_t *bar = (lv_obj_t *)lv_event_get_target(e);
    top_bar_ctx_t *ctx = (top_bar_ctx_t *)lv_obj_get_user_data(bar);
    if (ctx != NULL) {
        if (ctx->timer != NULL) {
            lv_timer_delete(ctx->timer);
        }
        lv_free(ctx);
        lv_obj_set_user_data(bar, NULL);
    }
}

lv_obj_t *ui_top_bar_create(lv_obj_t *parent)
{
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(bar, UI_SCREEN_W, UI_TOP_BAR_H);
    lv_obj_set_pos(bar, 0, UI_TOP_BAR_Y);
    lv_obj_set_style_bg_opa(bar, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_radius(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);

    /* 左侧时间（16:10） */
    lv_obj_t *time_lbl = ui_label(bar, "--:--", &lv_font_montserrat_20, 0xFFFFFF);
    lv_obj_align(time_lbl, LV_ALIGN_LEFT_MID, 20, 0);

    /* 中间灵动岛胶囊占位：x=132, y=5, 196x37, radius=100, #FFFFFF */
    lv_obj_t *island = lv_obj_create(bar);
    lv_obj_remove_flag(island, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(island, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(island, 196, 37);
    lv_obj_set_pos(island, 132, 5);
    lv_obj_set_style_bg_color(island, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(island, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(island, 0, 0);
    lv_obj_set_style_radius(island, 100, 0);
    lv_obj_set_style_pad_all(island, 0, 0);

    /* 灵动岛内占位缩略图框（27x27），垂直居中 */
    lv_obj_t *thumb = lv_obj_create(island);
    lv_obj_remove_flag(thumb, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(thumb, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(thumb, 27, 27);
    lv_obj_align(thumb, LV_ALIGN_LEFT_MID, 15, 0);
    lv_obj_set_style_bg_color(thumb, lv_color_hex(0xE5E5EA), 0);
    lv_obj_set_style_bg_opa(thumb, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(thumb, 1, 0);
    lv_obj_set_style_border_color(thumb, lv_color_hex(0xD1D1D6), 0);
    lv_obj_set_style_radius(thumb, 4, 0);
    lv_obj_set_style_pad_all(thumb, 0, 0);

    lv_obj_t *thumb_ico = ui_label(thumb, LV_SYMBOL_AUDIO, &lv_font_montserrat_14, 0x727272);
    lv_obj_center(thumb_ico);

    /* 灵动岛占位文本：中线与封面图标对齐 */
    lv_obj_t *island_lbl = ui_label(island, "SakuraPod", ui_font_novel_tag(), 0x727272);
    lv_obj_set_width(island_lbl, 132);
    lv_label_set_long_mode(island_lbl, LV_LABEL_LONG_DOT);
    lv_obj_align(island_lbl, LV_ALIGN_LEFT_MID, 48, 0);

    /* 右侧状态图标：WiFi + 电池，固定右对齐偏移，避免动态文字长度变化导致重叠 */
    lv_obj_t *batt_lbl = ui_label(bar, LV_SYMBOL_BATTERY_FULL, &lv_font_montserrat_20, 0xFFFFFF);
    lv_obj_align(batt_lbl, LV_ALIGN_RIGHT_MID, -18, 0);

    lv_obj_t *wifi_lbl = ui_label(bar, "", &lv_font_montserrat_16, 0xFFFFFF);
    lv_obj_align(wifi_lbl, LV_ALIGN_RIGHT_MID, -56, 0);

    top_bar_ctx_t *ctx = (top_bar_ctx_t *)lv_malloc_zeroed(sizeof(top_bar_ctx_t));
    if (ctx != NULL) {
        ctx->time_lbl = time_lbl;
        ctx->wifi_lbl = wifi_lbl;
        ctx->batt_lbl = batt_lbl;
        ctx->timer = lv_timer_create(top_bar_tick, 1000, ctx);
        lv_obj_set_user_data(bar, ctx);
        lv_obj_add_event_cb(bar, top_bar_delete_cb, LV_EVENT_DELETE, NULL);
        top_bar_tick(ctx->timer);
    }

    /* 支持从顶部栏任意位置下拉呼出控制中心 */
    ui_gesture_bubble_events(bar);
    ui_shell_bind_control_center_trigger(bar);
    return bar;
}
