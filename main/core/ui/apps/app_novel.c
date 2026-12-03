/**
 * @file app_novel.c
 * @brief 小说 App 书架首页：真实书架 + 每行 3 本铺满 + 封面缓存 + 返回本页时刷新。
 */
#include "core/ui/apps/app_novel.h"
#include "core/ui/apps/app_novel_common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/api/pod_fs.h"
#include "core/ui/novel_cover_ui.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_page.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"

#include "novel_cache.h"
#include "novel_log.h"
#include "novel_store.h"

#define GRID_GAP 8
#define CARD_W ((UI_SCREEN_W - 2 * UI_PAGE_PAD_X - 2 * GRID_GAP) / 3)
#define COVER_H (CARD_W * 4 / 3)

static const char *TAG = "app_novel";

static novel_shelf_book_t *s_shelf;
static int s_shelf_n;
static lv_obj_t *s_box;

static void set_cache_root(void)
{
    if (pod_fs_ready()) {
        char p[80];
        snprintf(p, sizeof(p), "%s/novel", pod_fs_root());
        novel_cache_set_root(p);
    } else {
        novel_cache_set_root(NULL);
    }
}

static void open_search_cb(lv_event_t *e)
{
    (void)e;
    ui_page_open(app_novel_search_desc(), NULL);
}

static void book_click_cb(lv_event_t *e)
{
    lv_obj_t *obj = (lv_obj_t *)lv_event_get_target(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(obj);
    if (s_shelf == NULL || idx < 0 || idx >= s_shelf_n) {
        return;
    }
    novel_book_ref_t *r = novel_ref_new(s_shelf[idx].source_id, s_shelf[idx].url,
                                        s_shelf[idx].title);
    if (r != NULL) {
        ui_page_open(app_novel_detail_desc(), r);
    }
}

static void make_search_bar(lv_obj_t *parent)
{
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_set_size(bar, UI_SCREEN_W - 2 * UI_PAGE_PAD_X, 44);
    lv_obj_set_style_bg_color(bar, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(bar, 22, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_pad_left(bar, 16, 0);
    lv_obj_set_style_pad_right(bar, 16, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    ui_label(bar, "搜索书架或图书...", ui_font_novel(), UI_COLOR_TEXT_3);
    ui_clickable_bind(bar, open_search_cb);
}

static void make_book_card(lv_obj_t *parent, const novel_shelf_book_t *b, int idx)
{
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_set_size(card, CARD_W, COVER_H + 50);
    lv_obj_set_style_bg_opa(card, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_set_style_pad_row(card, 4, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *cover_box = lv_obj_create(card);
    lv_obj_set_size(cover_box, CARD_W, COVER_H);
    lv_obj_set_style_bg_color(cover_box, lv_color_hex(UI_COLOR_SURFACE_2), 0);
    lv_obj_set_style_bg_opa(cover_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(cover_box, 0, 0);
    lv_obj_set_style_radius(cover_box, 12, 0);
    lv_obj_set_style_pad_all(cover_box, 0, 0);
    lv_obj_set_style_clip_corner(cover_box, true, 0);
    lv_obj_remove_flag(cover_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(cover_box, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *img = lv_image_create(cover_box);
    lv_obj_set_size(img, CARD_W, COVER_H);
    lv_obj_set_pos(img, 0, 0);
    novel_cover_ui_request(img, b->cover_url);

    ui_label(card, b->title, ui_font_novel(), UI_COLOR_TEXT);

    char prog[48];
    if (b->chapter_index > 0) {
        snprintf(prog, sizeof(prog), "读到第 %d 章", b->chapter_index + 1);
    } else {
        snprintf(prog, sizeof(prog), "未开始");
    }
    ui_label(card, prog, ui_font_novel(), UI_COLOR_TEXT_3);

    lv_obj_set_user_data(card, (void *)(intptr_t)idx);
    ui_clickable_bind(card, book_click_cb);
}

/* 重新读取书架并重建卡片（初次构建 + 从子页返回都调用） */
static void reload_books(void)
{
    free(s_shelf);
    s_shelf = NULL;
    s_shelf_n = 0;
    if (s_box == NULL) {
        return;
    }
    lv_obj_clean(s_box);

    if (!pod_fs_ready()) {
        ui_label(s_box, "未插入 SD 卡，书架不可用", ui_font_novel(),
                 UI_COLOR_WARN);
        return;
    }
    int n = novel_store_load(&s_shelf, &s_shelf_n);
    NOVEL_LOGI(TAG, "shelf reload: %d books", n);
    if (n <= 0) {
        lv_obj_t *empty = ui_label_wrap(s_box, "书架空空\n点上方搜索添加想看的书",
                                        ui_font_novel(), UI_COLOR_TEXT_3,
                                        UI_SCREEN_W - 2 * UI_PAGE_PAD_X);
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
        return;
    }
    for (int i = 0; i < s_shelf_n; i++) {
        make_book_card(s_box, &s_shelf[i], i);
    }
}

static void novel_build(ui_page_t *page, void *arg)
{
    (void)arg;
    s_shelf = NULL;
    s_shelf_n = 0;
    s_box = NULL;
    set_cache_root();

    lv_obj_t *parent = ui_page_content(page);
    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, UI_SCREEN_W, UI_SCREEN_H - UI_HEADER_H);
    lv_obj_set_pos(root, 0, 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_radius(root, 0, 0);
    lv_obj_set_style_pad_all(root, 0, 0);
    lv_obj_set_style_pad_top(root, 8, 0);
    lv_obj_set_style_pad_row(root, 12, 0);
    lv_obj_set_scroll_dir(root, LV_DIR_VER);
    lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(root, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    make_search_bar(root);

    s_box = lv_obj_create(root);
    lv_obj_set_width(s_box, UI_SCREEN_W);
    lv_obj_set_height(s_box, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(s_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_box, 0, 0);
    lv_obj_set_style_pad_all(s_box, 0, 0);
    lv_obj_set_style_pad_left(s_box, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(s_box, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_column(s_box, GRID_GAP, 0);
    lv_obj_set_style_pad_row(s_box, 16, 0);
    lv_obj_set_flex_flow(s_box, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(s_box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
    lv_obj_remove_flag(s_box, LV_OBJ_FLAG_SCROLLABLE);

    reload_books();
}

static void novel_exit(ui_page_t *page)
{
    (void)page;
    free(s_shelf);
    s_shelf = NULL;
    s_shelf_n = 0;
    s_box = NULL;
}

static void novel_resume(ui_page_t *page)
{
    (void)page;
    reload_books();
}

const ui_page_desc_t app_novel_page_desc = {
    .id = "novel",
    .title = "小说",
    .build = novel_build,
    .on_resume = novel_resume,
    .on_exit = novel_exit,
};
