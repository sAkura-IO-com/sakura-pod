/**
 * @file ui_shell.c
 * @brief 主屏（音乐首页）+ 覆盖式控制中心/应用列表
 *
 * 布局：
 *   主屏：音乐 4 页容器（文件夹/歌曲/首页/设置），首页为系统首页；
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
#include "core/ui/apps/app_music.h"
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
    /* 音乐首页即系统首页；音乐模块内部创建 4 页容器并挂手势 */
    return music_root_create(screen);
}

static void ensure_control_center(void *ctx)
{
    page_control_center_ensure((lv_obj_t *)ctx);
    ui_gesture_bubble_events((lv_obj_t *)ctx);
}

static void ensure_app_list(void *ctx)
{
    page_app_list_ensure((lv_obj_t *)ctx);
    ui_gesture_bubble_events((lv_obj_t *)ctx);
}

/* 创建一个覆盖页：独立 screen + 全屏黑面板；内容首次展开时构建。 */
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

    ui_drawer_t *d = ui_gesture_drawer_create(scr, panel, closed_y);
    if (d != NULL) {
        ui_gesture_drawer_set_ensure(d,
                                     is_control_center ? ensure_control_center
                                                       : ensure_app_list,
                                     panel);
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
    if (s_cc == NULL || obj == NULL) {
        return;
    }
    ui_gesture_drawer_bind_open(s_cc, obj);
}

void ui_shell_bind_app_list_trigger(lv_obj_t *obj)
{
    if (s_apps == NULL || obj == NULL) {
        return;
    }
    ui_gesture_drawer_bind_open(s_apps, obj);
}

void ui_shell_goto_control_center(void)
{
    ui_gesture_drawer_show(s_cc);
}

void ui_shell_goto_home(void)
{
    ui_gesture_close_open_drawer();
    music_root_go_home();
}

void ui_shell_goto_app_list(void)
{
    ui_gesture_drawer_show(s_apps);
}
