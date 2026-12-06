/**
 * @file ui_header.c
 * @brief 统一页面标题栏实现
 */
#include "core/ui/ui_header.h"

#include <stdio.h>
#include <string.h>

#include "core/api/pod_time.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"

static void time_tick_cb(lv_timer_t *t)
{
    lv_obj_t *label = (lv_obj_t *)lv_timer_get_user_data(t);
    if (label == NULL) {
        return;
    }
    pod_time_t now;
    char buf[8];
    if (pod_time_get(&now)) {
        snprintf(buf, sizeof(buf), "%02u:%02u", now.hour, now.minute);
    } else {
        snprintf(buf, sizeof(buf), "--:--");
    }
    if (strcmp(lv_label_get_text(label), buf) != 0) {
        lv_label_set_text(label, buf);
    }
}

static void header_delete_cb(lv_event_t *e)
{
    lv_obj_t *header = (lv_obj_t *)lv_event_get_target(e);
    lv_timer_t *t = (lv_timer_t *)lv_obj_get_user_data(header);
    if (t != NULL) {
        lv_timer_delete(t);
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
    lv_obj_set_width(title_label, 320);
    lv_label_set_long_mode(title_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_align(title_label, LV_ALIGN_LEFT_MID, UI_PAGE_PAD_X, 0);

    lv_obj_t *time_label = ui_label(header, "--:--", ui_font_title(),
                                    UI_COLOR_TEXT);
    lv_obj_align(time_label, LV_ALIGN_RIGHT_MID, -UI_PAGE_PAD_X, 0);

    lv_timer_t *timer = lv_timer_create(time_tick_cb, 1000, time_label);
    lv_obj_set_user_data(header, timer);
    lv_obj_add_event_cb(header, header_delete_cb, LV_EVENT_DELETE, NULL);
    time_tick_cb(timer);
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
