/**
 * @file app_novel_detail.c
 * @brief 书籍详情页：封面/作者/分类/字数/简介 + 加入书架 + 续读 + 目录。
 *        缓存优先展示，后台刷新。
 */
#include "core/ui/apps/app_novel_common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/api/pod_fs.h"
#include "core/api/pod_ui.h"
#include "core/ui/novel_cover_ui.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_page.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"
#include "core/utils/task_psram.h"

#include "novel_api.h"
#include "novel_book_cache.h"
#include "novel_cache.h"
#include "novel_store.h"

static novel_book_ref_t *s_ref;
static novel_book_detail_t s_detail;
static bool s_has_detail;
static volatile bool s_alive;
static lv_obj_t *s_cover;
static lv_obj_t *s_title;
static lv_obj_t *s_author;
static lv_obj_t *s_meta;
static lv_obj_t *s_intro;
static lv_obj_t *s_shelf_btn;

static void set_cache_root(void)
{
    if (pod_fs_ready()) {
        char p[80];
        snprintf(p, sizeof(p), "%s/novel", pod_fs_root());
        novel_cache_set_root(p);
    }
}

static void fill_detail(void)
{
    if (s_title != NULL) {
        lv_label_set_text(s_title, s_detail.title ? s_detail.title
                                                   : (s_ref && s_ref->title[0] ? s_ref->title : "书籍详情"));
    }
    if (s_author != NULL) {
        lv_label_set_text(s_author, s_detail.author ? s_detail.author : "未知作者");
    }
    if (s_meta != NULL) {
        char buf[192];
        snprintf(buf, sizeof(buf), "%s%s%s", s_detail.kind ? s_detail.kind : "",
                 (s_detail.kind && s_detail.word_count) ? " · " : "",
                 s_detail.word_count ? s_detail.word_count : "");
        lv_label_set_text(s_meta, buf);
    }
    if (s_intro != NULL) {
        lv_label_set_text(s_intro, s_detail.intro ? s_detail.intro : "（暂无简介）");
    }
    if (s_cover != NULL && s_detail.cover_url != NULL) {
        novel_cover_ui_request(s_cover, s_detail.cover_url);
    }
}

typedef struct {
    novel_book_detail_t d;
} detail_res_t;

static void apply_cb(void *p)
{
    detail_res_t *r = (detail_res_t *)p;
    if (!s_alive) {
        novel_detail_free(&r->d);
        free(r);
        return;
    }
    novel_detail_free(&s_detail);
    s_detail = r->d;
    s_has_detail = true;
    if (pod_fs_ready() && s_ref != NULL) {
        novel_book_detail_save(s_ref->source_id, s_ref->book_url, &s_detail);
    }
    fill_detail();
    free(r);
}

static void fetch_job(void *arg)
{
    novel_book_ref_t *ref = (novel_book_ref_t *)arg;
    detail_res_t *r = (detail_res_t *)calloc(1, sizeof(*r));
    if (r != NULL) {
        novel_book_detail_t d;
        memset(&d, 0, sizeof(d));
        if (novel_api_detail(ref->source_id, ref->book_url, &d) == ESP_OK) {
            r->d = d;
            lv_async_call(apply_cb, r);
        } else {
            free(r);
        }
    }
    free(ref);
    vTaskDelete(NULL);
}

static void open_reader(int index, int page)
{
    novel_reader_arg_t *a = (novel_reader_arg_t *)calloc(1, sizeof(*a));
    if (a == NULL || s_ref == NULL) {
        free(a);
        return;
    }
    a->ref = *s_ref;
    a->index = index;
    a->page = page;
    ui_page_open(app_novel_reader_desc(), a);
}

static void start_reading_cb(lv_event_t *e)
{
    (void)e;
    int chapter = 0, page = 0;
    if (s_ref != NULL) {
        novel_store_get_progress(s_ref->book_url, &chapter, &page);
    }
    open_reader(chapter, page);
}

static void open_toc_cb(lv_event_t *e)
{
    (void)e;
    if (s_ref != NULL) {
        novel_book_ref_t *r = novel_ref_dup(s_ref);
        if (r != NULL) {
            ui_page_open(app_novel_toc_desc(), r);
        }
    }
}

static void add_shelf_cb(lv_event_t *e)
{
    (void)e;
    if (s_ref == NULL) {
        return;
    }
    novel_shelf_book_t b;
    memset(&b, 0, sizeof(b));
    snprintf(b.source_id, sizeof(b.source_id), "%s", s_ref->source_id);
    snprintf(b.url, sizeof(b.url), "%s", s_ref->book_url);
    snprintf(b.title, sizeof(b.title), "%s",
             s_detail.title ? s_detail.title : s_ref->title);
    snprintf(b.author, sizeof(b.author), "%s", s_detail.author ? s_detail.author : "");
    snprintf(b.cover_url, sizeof(b.cover_url), "%s",
             s_detail.cover_url ? s_detail.cover_url : "");
    int ch = 0, pg = 0;
    novel_store_get_progress(s_ref->book_url, &ch, &pg);
    b.chapter_index = ch;
    b.page = pg;
    if (novel_store_add(&b) == 0) {
        pod_ui_toast("已加入书架");
        if (s_shelf_btn != NULL) {
            lv_obj_add_state(s_shelf_btn, LV_STATE_DISABLED);
        }
    } else {
        pod_ui_toast("加入失败（无 SD 卡？）");
    }
}

static void detail_build(ui_page_t *page, void *arg)
{
    s_alive = true;
    s_ref = (novel_book_ref_t *)arg;
    s_has_detail = false;
    memset(&s_detail, 0, sizeof(s_detail));
    set_cache_root();

    lv_obj_t *parent = ui_page_content(page);
    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, UI_SCREEN_W, UI_SCREEN_H - UI_HEADER_H);
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_radius(root, 0, 0);
    lv_obj_set_style_pad_left(root, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(root, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_top(root, UI_SPACE_M, 0);
    lv_obj_set_style_pad_row(root, UI_SPACE_S, 0);
    lv_obj_set_scroll_dir(root, LV_DIR_VER);
    lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);

    /* 顶部：封面 + 信息 */
    lv_obj_t *head = lv_obj_create(root);
    lv_obj_set_width(head, UI_SCREEN_W - 2 * UI_PAGE_PAD_X);
    lv_obj_set_height(head, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(head, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(head, 0, 0);
    lv_obj_set_style_pad_all(head, 0, 0);
    lv_obj_set_style_pad_column(head, UI_SPACE_M, 0);
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
    lv_obj_remove_flag(head, LV_OBJ_FLAG_SCROLLABLE);

    s_cover = lv_image_create(head);
    lv_obj_set_size(s_cover, 120, 160);
    lv_obj_set_style_bg_color(s_cover, lv_color_hex(UI_COLOR_SURFACE_2), 0);
    lv_obj_set_style_bg_opa(s_cover, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_cover, 12, 0);
    lv_obj_set_style_clip_corner(s_cover, true, 0);

    lv_obj_t *info = lv_obj_create(head);
    lv_obj_set_width(info, UI_SCREEN_W - 2 * UI_PAGE_PAD_X - 120 - UI_SPACE_M);
    lv_obj_set_height(info, 160);
    lv_obj_set_style_bg_opa(info, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(info, 0, 0);
    lv_obj_set_style_pad_all(info, 0, 0);
    lv_obj_set_style_pad_row(info, 6, 0);
    lv_obj_set_flex_flow(info, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(info, LV_OBJ_FLAG_SCROLLABLE);
    s_title = ui_label_wrap(info, s_ref ? s_ref->title : "书籍详情",
                            ui_font_novel(), UI_COLOR_TEXT,
                            UI_SCREEN_W - 2 * UI_PAGE_PAD_X - 120 - UI_SPACE_M);
    s_author = ui_label(info, "加载中…", ui_font_novel(), UI_COLOR_TEXT_2);
    s_meta = ui_label(info, "", ui_font_novel(), UI_COLOR_TEXT_3);

    s_intro = ui_label_wrap(root, "正在加载简介…", ui_font_novel(), UI_COLOR_TEXT_2,
                            UI_SCREEN_W - 2 * UI_PAGE_PAD_X);

    /* 按钮 */
    lv_obj_t *btns = lv_obj_create(root);
    lv_obj_set_width(btns, UI_SCREEN_W - 2 * UI_PAGE_PAD_X);
    lv_obj_set_height(btns, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(btns, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(btns, 0, 0);
    lv_obj_set_style_pad_all(btns, 0, 0);
    lv_obj_set_style_pad_column(btns, UI_SPACE_S, 0);
    lv_obj_set_flex_flow(btns, LV_FLEX_FLOW_ROW);
    lv_obj_remove_flag(btns, LV_OBJ_FLAG_SCROLLABLE);

    s_shelf_btn = ui_button(btns, "加入书架", 130, 64, add_shelf_cb);
    ui_button(btns, "开始阅读", 150, 64, start_reading_cb);
    ui_button(btns, "目录", 100, 64, open_toc_cb);

    if (s_ref != NULL && novel_store_has(s_ref->book_url) && s_shelf_btn != NULL) {
        lv_obj_add_state(s_shelf_btn, LV_STATE_DISABLED);
    }

    /* 先读缓存 */
    if (s_ref != NULL && novel_book_detail_load(s_ref->source_id, s_ref->book_url,
                                                &s_detail) == 0) {
        s_has_detail = true;
        fill_detail();
    }

    /* 后台刷新 */
    novel_book_ref_t *ref = novel_ref_dup(s_ref);
    if (ref != NULL) {
        task_create_psram_stack(fetch_job, "novel_detail", 8192, ref, 4, NULL, 1);
    }
}

static void detail_exit(ui_page_t *page)
{
    (void)page;
    s_alive = false;
    novel_detail_free(&s_detail);
    s_ref = NULL;
    s_cover = s_title = s_author = s_meta = s_intro = s_shelf_btn = NULL;
}

static void detail_destroy(void *arg)
{
    free(arg);
}

static const ui_page_desc_t s_desc = {
    .id = "novel_detail",
    .title = "书籍详情",
    .build = detail_build,
    .on_exit = detail_exit,
    .on_destroy = detail_destroy,
};

const ui_page_desc_t *app_novel_detail_desc(void)
{
    return &s_desc;
}
