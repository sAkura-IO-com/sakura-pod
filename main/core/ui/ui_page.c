/**
 * @file ui_page.c
 * @brief 页面栈实现
 */
#include "core/ui/ui_page.h"

#include "core/ui/ui_gesture.h"
#include "core/ui/ui_theme.h"

#include "esp_log.h"

static const char *TAG = "ui_page";

#define PAGE_MAX     4
#define PAGE_ANIM_MS 120

typedef struct ui_page {
    const ui_page_desc_t *desc;
    void *arg;
    lv_obj_t *screen;
    lv_obj_t *content;
} ui_page_t;

static ui_page_t s_stack[PAGE_MAX];
static size_t s_depth;
static lv_obj_t *s_root;

static bool edge_back_cb(void *ctx)
{
    (void)ctx;
    return ui_page_close();
}

void ui_page_init(lv_obj_t *root)
{
    s_root = root;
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

    lv_obj_t *scr = lv_obj_create(NULL);
    if (scr == NULL) {
        return NULL;
    }
    lv_obj_remove_style_all(scr);
    lv_obj_add_style(scr, ui_style_screen(), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(scr, UI_SCREEN_W, UI_SCREEN_H);

    lv_obj_t *content = lv_obj_create(scr);
    lv_obj_remove_flag(content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(content, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_pos(content, 0, 0);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(content, 0, 0);
    lv_obj_set_style_radius(content, 0, 0);
    lv_obj_set_style_pad_all(content, 0, 0);

    ui_page_t *page = &s_stack[s_depth];
    page->desc = desc;
    page->arg = arg;
    page->screen = scr;
    page->content = content;

    desc->build(page, arg);

    /* 页面内的按压要冒泡到 screen，边缘返回才收得到 */
    ui_gesture_attach_edge_back(scr, edge_back_cb, NULL);

    s_depth++;
    lv_screen_load_anim(scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, PAGE_ANIM_MS, 0, false);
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
    lv_obj_t *prev = (s_depth >= 2) ? s_stack[s_depth - 2].screen : s_root;

    if (page->desc->on_exit != NULL) {
        page->desc->on_exit(page);
    }
    if (page->desc->on_destroy != NULL) {
        page->desc->on_destroy(page->arg);
    }
    ui_gesture_detach_edge_back(page->screen);
    s_depth--;

    lv_screen_load_anim(prev, LV_SCR_LOAD_ANIM_MOVE_RIGHT, PAGE_ANIM_MS, 0, true);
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
        ui_gesture_detach_edge_back(page->screen);
        lv_obj_delete(page->screen);
        if (page->desc->on_destroy != NULL) {
            page->desc->on_destroy(page->arg);
        }
        s_depth--;
    }
    if (s_root != NULL) {
        lv_screen_load(s_root);
    }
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
