/**
 * @file ui_shell.c
 * @brief 主屏（首页横向 pager）+ 覆盖式控制中心/应用列表
 *
 * 布局：
 *   主屏：横向 pager（-1 / 表盘 / 活动 / 快捷），保持不动；
 *   控制中心：独立 screen + 460×460 面板，closed_y = -460，从顶部盖下来；
 *   应用列表：独立 screen + 460×460 面板，closed_y = +460，从底部盖上来。
 *
 * 手势：全部交给 ui_gesture。
 *   - 横向拖 → 翻一页（夹紧 ±1）；
 *   - 纵向拖 → 打开/关闭抽屉（列表还能滚时让给列表）；
 *   - 抽屉面板上反向拖 → 关闭。
 */
#include "core/ui/ui_shell.h"

#include "core/ui/pages/page_app_list.h"
#include "core/ui/pages/page_control_center.h"
#include "core/ui/pages/page_home.h"
#include "core/ui/ui_gesture.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"

#include "esp_log.h"

static const char *TAG = "ui_shell";

static lv_obj_t *s_pager = NULL;
static ui_drawer_t *s_cc = NULL;
static ui_drawer_t *s_apps = NULL;

static lv_obj_t *home_pager_create(lv_obj_t *screen)
{
    lv_obj_t *pager = lv_obj_create(screen);
    lv_obj_set_size(pager, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_pos(pager, 0, 0);
    lv_obj_set_style_bg_opa(pager, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(pager, 0, 0);
    lv_obj_set_style_radius(pager, 0, 0);
    lv_obj_set_style_pad_all(pager, 0, 0);
    lv_obj_set_style_pad_column(pager, 0, 0);
    lv_obj_set_scroll_snap_x(pager, LV_SCROLL_SNAP_NONE);
    lv_obj_remove_flag(pager, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_remove_flag(pager, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_set_scrollbar_mode(pager, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_flex_flow(pager, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(pager, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);

    page_home_build(pager);
    ui_gesture_attach_pager(pager, UI_SCREEN_W, 4);
    return pager;
}

/* 创建一个覆盖页：独立 screen + 全屏黑面板 + 内容 + 抽屉注册 */
static ui_drawer_t *overlay_create(int32_t closed_y, bool is_control_center)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr);
    lv_obj_add_style(scr, ui_style_screen(), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(scr, UI_SCREEN_W, UI_SCREEN_H);

    lv_obj_t *panel = lv_obj_create(scr);
    lv_obj_set_size(panel, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_pos(panel, 0, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_radius(panel, 0, 0);
    lv_obj_set_style_pad_all(panel, 0, 0);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    if (is_control_center) {
        page_control_center_ensure(panel);
    } else {
        page_app_list_ensure(panel);
    }

    ui_drawer_t *d = ui_gesture_drawer_create(scr, panel, closed_y);
    if (d != NULL) {
        /* 面板内所有子控件的按压冒泡到 panel，反向拖动即可关闭 */
        ui_gesture_bubble_events(panel);
        ui_gesture_drawer_bind_open(d, s_pager);
    }
    return d;
}

void ui_shell_create(lv_obj_t *screen)
{
    s_pager = home_pager_create(screen);

    /* -460：从顶部下拉；+460：从底部上滑 */
    s_cc = overlay_create(-UI_SCREEN_H, true);
    s_apps = overlay_create(UI_SCREEN_H, false);

    ESP_LOGI(TAG, "overlay shell ready (home pager + cc/apps)");
}

lv_obj_t *ui_shell_home_pager(void)
{
    return s_pager;
}

void ui_shell_bind_control_center_trigger(lv_obj_t *obj)
{
    ui_gesture_drawer_bind_open(s_cc, obj);
}

void ui_shell_bind_app_list_trigger(lv_obj_t *obj)
{
    ui_gesture_drawer_bind_open(s_apps, obj);
}

void ui_shell_goto_control_center(void)
{
    ui_gesture_drawer_show(s_cc);
}

void ui_shell_goto_home(void)
{
    ui_gesture_close_open_drawer();
}

void ui_shell_goto_app_list(void)
{
    ui_gesture_drawer_show(s_apps);
}
