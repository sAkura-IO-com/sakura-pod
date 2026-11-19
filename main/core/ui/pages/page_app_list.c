/**
 * @file page_app_list.c
 * @brief 应用列表：旧项目样式，网格/列表两种布局可切换
 *
 * 网格：3 列等分（图标 96px 纯色圆），左右边距 UI_PAGE_PAD_X，pad_row 22；
 * 列表：100px 行，图标 64px，左图标右文字；
 * 外层统一竖向滚动，4px 滚动条；标题栏 64px，无返回按钮
 * （返回统一走“左边缘右滑”，抽屉通过下拉标题栏或手势关闭）。
 */
#include "core/ui/pages/page_app_list.h"

#include <string.h>

#include "core/ui/ui_font.h"
#include "core/ui/ui_gesture.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"

#include "esp_log.h"

static const char *TAG = "page_apps";

#define APPS_HEADER_H   UI_HEADER_H
/* 网格可用宽度 = 屏宽 - 页面左右边距；3 列等分后余数作为列间距 */
#define APPS_GRID_W     (UI_SCREEN_W - 2 * UI_PAGE_PAD_X)
#define APPS_CELL_W     (APPS_GRID_W / 3)
#define APPS_CELL_GAP   ((APPS_GRID_W - APPS_CELL_W * 3) / 2)
#define APPS_ICON_BIG   96
#define APPS_ICON_SMALL 64

static bool s_built = false;
static lv_obj_t *s_scroll = NULL;
static lv_obj_t *s_content = NULL;
static ui_app_layout_t s_layout = UI_APP_LAYOUT_GRID;

static void app_cell_cb(lv_event_t *e)
{
    if (ui_gesture_did_drag()) {
        return;   /* 抽屉拖拽/边缘手势期间不触发点击 */
    }
    const ui_app_entry_t *app =
        (const ui_app_entry_t *)lv_obj_get_user_data(lv_event_get_target(e));
    if (app != NULL) {
        ui_app_open(app);
    }
}

static lv_obj_t *cell_create(lv_obj_t *parent, const ui_app_entry_t *app,
                             bool grid)
{
    lv_obj_t *cell = lv_obj_create(parent);
    lv_obj_remove_flag(cell, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(cell, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(cell, lv_color_hex(UI_COLOR_SURFACE_2),
                              LV_STATE_PRESSED);
    lv_obj_set_style_border_width(cell, 0, 0);
    lv_obj_set_style_outline_width(cell, 0, 0);
    lv_obj_set_style_pad_all(cell, 0, 0);

    if (grid) {
        lv_obj_set_size(cell, APPS_CELL_W, LV_SIZE_CONTENT);
        lv_obj_set_style_radius(cell, 24, 0);
        lv_obj_set_style_pad_top(cell, 6, 0);
        lv_obj_set_style_pad_bottom(cell, 6, 0);
        lv_obj_set_flex_flow(cell, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(cell, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
    } else {
        lv_obj_set_size(cell, LV_PCT(100), UI_MENU_ROW_H);
        lv_obj_set_style_radius(cell, 20, 0);
        lv_obj_set_style_pad_left(cell, 12, 0);
        lv_obj_set_style_pad_column(cell, 22, 0);
        lv_obj_set_flex_flow(cell, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(cell, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
    }

    ui_icon_circle(cell, app->icon, grid ? APPS_ICON_BIG : APPS_ICON_SMALL,
                   app->color_a, app->color_b,
                   grid ? ui_font_title() : ui_font_body());

    lv_obj_t *name = ui_label(cell, app->name, ui_font_row_title(),
                              UI_COLOR_TEXT);
    if (grid) {
        lv_obj_set_style_pad_top(name, 10, 0);
    }

    if (app->page != NULL) {
        lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_user_data(cell, (void *)app);
        lv_obj_add_event_cb(cell, app_cell_cb, LV_EVENT_CLICKED, NULL);
    } else {
        lv_obj_set_style_opa(cell, LV_OPA_40, 0);
    }
    return cell;
}

static void build_content(void)
{
    if (s_content == NULL) {
        return;
    }
    lv_obj_clean(s_content);

    size_t total = 0;
    const ui_app_entry_t *apps = ui_apps_all(&total);

    if (s_layout == UI_APP_LAYOUT_GRID) {
        lv_obj_set_flex_flow(s_content, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_flex_align(s_content, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_left(s_content, UI_PAGE_PAD_X, 0);
        lv_obj_set_style_pad_right(s_content, UI_PAGE_PAD_X, 0);
        lv_obj_set_style_pad_row(s_content, 22, 0);
        lv_obj_set_style_pad_column(s_content, APPS_CELL_GAP, 0);
    } else {
        lv_obj_set_flex_flow(s_content, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(s_content, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_left(s_content, UI_PAGE_PAD_X, 0);
        lv_obj_set_style_pad_right(s_content, UI_PAGE_PAD_X, 0);
        lv_obj_set_style_pad_row(s_content, 10, 0);
        lv_obj_set_style_pad_column(s_content, 0, 0);
    }
    lv_obj_set_style_pad_top(s_content, 14, 0);
    lv_obj_set_style_pad_bottom(s_content, 30, 0);

    size_t built = 0;
    for (size_t i = 0; i < total; i++) {
        /* WiFi/蓝牙已在设置页有入口，应用列表不再重复展示；
           注册表保留条目，控制中心/设置仍可通过 pod_ui_open_app 打开。 */
        if (strcmp(apps[i].id, "wifi") == 0 ||
            strcmp(apps[i].id, "bluetooth") == 0) {
            continue;
        }
        cell_create(s_content, &apps[i], s_layout == UI_APP_LAYOUT_GRID);
        built++;
    }
    /* 重建后必须重新给新格子加 EVENT_BUBBLE：否则抽屉手势收不到按下事件，
       ui_gesture_did_drag 会一直是 true，所有点击被误抑制。 */
    ui_gesture_bubble_events(s_content);

    ESP_LOGI(TAG, "app list built: %u apps (%s)", (unsigned)built,
             s_layout == UI_APP_LAYOUT_GRID ? "grid" : "list");
}

void page_app_list_ensure(lv_obj_t *page)
{
    if (s_built) {
        return;
    }
    s_built = true;
    s_layout = ui_app_layout();

    ui_header_create(page, "应用列表");

    s_scroll = lv_obj_create(page);
    lv_obj_set_pos(s_scroll, 0, APPS_HEADER_H);
    lv_obj_set_size(s_scroll, UI_SCREEN_W, UI_SCREEN_H - APPS_HEADER_H);
    lv_obj_set_style_bg_opa(s_scroll, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_scroll, 0, 0);
    lv_obj_set_style_radius(s_scroll, 0, 0);
    lv_obj_set_style_pad_all(s_scroll, 0, 0);
    lv_obj_set_scroll_dir(s_scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_scroll, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(s_scroll, lv_color_hex(0x333333), LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(s_scroll, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(s_scroll, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(s_scroll, 2, LV_PART_SCROLLBAR);

    s_content = lv_obj_create(s_scroll);
    lv_obj_remove_flag(s_content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_content, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(s_content, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_content, 0, 0);
    lv_obj_set_style_radius(s_content, 0, 0);
    lv_obj_set_style_pad_all(s_content, 0, 0);

    build_content();
}

void page_app_list_set_layout(ui_app_layout_t layout)
{
    ui_app_set_layout(layout);
    if (s_layout == layout) {
        return;
    }
    s_layout = layout;
    build_content();
}

void page_app_list_refresh(void)
{
    build_content();
}
