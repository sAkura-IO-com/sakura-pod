/**
 * @file ui_page.c
 * @brief 页面栈实现
 */
#include "core/ui/ui_page.h"

#include "core/ui/ui_gesture.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_shell.h"
#include "core/ui/ui_theme.h"

#include "esp_log.h"

static const char *TAG = "ui_page";

#define PAGE_MAX     16
#define PAGE_ANIM_MS 120

typedef struct ui_page {
    const ui_page_desc_t *desc;
    void *arg;
    lv_obj_t *screen;
    lv_obj_t *content;
    lv_obj_t *edge_strip;   /* 左边缘 32px 手势捕获条（放在最上层） */
} ui_page_t;

static ui_page_t s_stack[PAGE_MAX];
static size_t s_depth;
static lv_obj_t *s_root;
/* 第一层页面是从哪个 screen 进来的（首页 / 应用列表 / 控制中心），
   返回时回到那里，而不是永远回首页。 */
static lv_obj_t *s_base_screen;

static bool edge_back_cb(void *ctx)
{
    (void)ctx;
    return ui_page_close();
}

void ui_page_init(lv_obj_t *root)
{
    s_root = root;
    s_base_screen = root;
    s_depth = 0;
}

ui_page_t *ui_page_open(const ui_page_desc_t *desc, void *arg)
{
    if (desc == NULL || desc->build == NULL) {
        return NULL;
    }
    if (s_depth >= PAGE_MAX) {
        ESP_LOGW(TAG, "page stack full (%u)", (unsigned)s_depth);
        return NULL;
    }
    /* 当前页即将被覆盖：通知它暂停（例如搜索页停掉后台搜索） */
    if (s_depth > 0 && s_stack[s_depth - 1].desc->on_pause != NULL) {
        s_stack[s_depth - 1].desc->on_pause(&s_stack[s_depth - 1]);
    }

    lv_obj_t *scr = lv_obj_create(NULL);
    if (scr == NULL) {
        return NULL;
    }
    lv_obj_remove_style_all(scr);
    lv_obj_add_style(scr, ui_style_screen(), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(scr, UI_SCREEN_W, UI_SCREEN_H);

    /* 统一标题栏：左上页面名，右上时间 */
    ui_header_create(scr, desc->title);

    lv_obj_t *content = lv_obj_create(scr);
    lv_obj_remove_flag(content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(content, UI_SCREEN_W, UI_SCREEN_H - UI_HEADER_H);
    lv_obj_set_pos(content, 0, UI_HEADER_H);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(content, 0, 0);
    lv_obj_set_style_radius(content, 0, 0);
    lv_obj_set_style_pad_all(content, 0, 0);

    if (s_depth == 0) {
        s_base_screen = lv_screen_active();
    }
    ui_page_t *page = &s_stack[s_depth];
    page->desc = desc;
    page->arg = arg;
    page->screen = scr;
    page->content = content;

    desc->build(page, arg);
    ui_gesture_attach_click_guard(scr);
    /* 所有页面支持下拉控制中心（控制中心抽屉由 ui_shell 创建） */
    ui_shell_bind_control_center_trigger(scr);

    /* 左边缘 32px 透明触摸条：专门捕获返回手势，避免被页面里的列表/按钮抢走。
       必须最后创建并置顶，PRESS_LOCK 保证手指滑到右侧也不会丢事件。 */
    lv_obj_t *strip = lv_obj_create(scr);
    lv_obj_remove_flag(strip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(strip, 32, UI_SCREEN_H);
    lv_obj_set_pos(strip, 0, 0);
    lv_obj_set_style_bg_opa(strip, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(strip, 0, 0);
    lv_obj_set_style_radius(strip, 0, 0);
    lv_obj_set_style_pad_all(strip, 0, 0);
    lv_obj_add_flag(strip, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_foreground(strip);
    page->edge_strip = strip;
    ui_gesture_attach_edge_back(strip, edge_back_cb, NULL);

    s_depth++;
    /* 页面跳转不做平移动画：只有首页横滑、控制中心/应用列表抽屉有动画 */
    lv_screen_load(scr);
    if (desc->on_enter != NULL) {
        desc->on_enter(page);
    }
    ESP_LOGI(TAG, "page open: %s (depth %u)", desc->id != NULL ? desc->id : "?",
             (unsigned)s_depth);
    return page;
}

bool ui_page_close(void)
{
    if (s_depth == 0) {
        return false;
    }
    ui_page_t *page = &s_stack[s_depth - 1];
    lv_obj_t *prev = (s_depth >= 2) ? s_stack[s_depth - 2].screen
                                    : s_base_screen;

    if (page->desc->on_exit != NULL) {
        page->desc->on_exit(page);
    }
    if (page->desc->on_destroy != NULL) {
        page->desc->on_destroy(page->arg);
    }
    ui_gesture_detach_edge_back(page->edge_strip);
    s_depth--;

    /* 直接切回上一屏并删除当前页（无平移动画） */
    lv_screen_load(prev);
    if (s_depth > 0 && s_stack[s_depth - 1].desc->on_resume != NULL) {
        s_stack[s_depth - 1].desc->on_resume(&s_stack[s_depth - 1]);
    }
    /* ⚠ 异步删除：本函数可能正处在 screen 的 PRESS/GESTURE 回调里，
       同步 lv_obj_delete 会释放正在处理事件的对象 → 重启闪退。 */
    lv_obj_delete_async(page->screen);
    ESP_LOGI(TAG, "page close: %s (depth %u)",
             page->desc->id != NULL ? page->desc->id : "?", (unsigned)s_depth);
    return true;
}

void ui_page_close_all(void)
{
    while (s_depth > 0) {
        ui_page_t *page = &s_stack[s_depth - 1];
        if (page->desc->on_exit != NULL) {
            page->desc->on_exit(page);
        }
        ui_gesture_detach_edge_back(page->edge_strip);
        lv_obj_delete_async(page->screen);
        if (page->desc->on_destroy != NULL) {
            page->desc->on_destroy(page->arg);
        }
        s_depth--;
    }
    lv_screen_load(s_base_screen != NULL ? s_base_screen : s_root);
}

size_t ui_page_depth(void)
{
    return s_depth;
}

bool ui_page_is_open(void)
{
    return s_depth > 0;
}

lv_obj_t *ui_page_content(ui_page_t *page)
{
    return (page != NULL) ? page->content : NULL;
}

lv_obj_t *ui_page_screen(ui_page_t *page)
{
    return (page != NULL) ? page->screen : NULL;
}

const char *ui_page_current_title(void)
{
    if (s_depth == 0) {
        return NULL;
    }
    return s_stack[s_depth - 1].desc->title;
}
