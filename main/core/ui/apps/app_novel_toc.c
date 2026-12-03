/**
 * @file app_novel_toc.c
 * @brief 目录页：缓存优先 + 进入即后台刷新（看更新）+ 当前章高亮 + 点击跳转。
 */
#include "core/ui/apps/app_novel_common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/api/pod_fs.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_page.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_vlist.h"
#include "core/ui/ui_widget.h"
#include "core/utils/task_psram.h"

#include "novel_api.h"
#include "novel_book_cache.h"
#include "novel_cache.h"
#include "novel_store.h"

static novel_book_ref_t *s_ref;
static novel_chapter_t *s_ch;
static int s_count;
static int s_current;
static ui_vlist_t *s_list;
static lv_obj_t *s_status;
static volatile bool s_alive;

typedef struct {
    novel_chapter_t *ch;
    int count;
} toc_res_t;

static void set_cache_root(void)
{
    if (pod_fs_ready()) {
        char p[80];
        snprintf(p, sizeof(p), "%s/novel", pod_fs_root());
        novel_cache_set_root(p);
    }
}

static void refresh_list(void)
{
    if (s_list != NULL) {
        ui_vlist_set_count(s_list, (uint32_t)s_count);
        ui_vlist_refresh(s_list);
        if (s_current > 0 && s_current < s_count) {
            ui_vlist_scroll_to(s_list, (uint32_t)s_current, false);
        }
    }
    if (s_status != NULL) {
        char b[64];
        snprintf(b, sizeof(b), "共 %d 章", s_count);
        lv_label_set_text(s_status, b);
    }
}

static void apply_cb(void *p)
{
    toc_res_t *r = (toc_res_t *)p;
    if (!s_alive) {
        novel_chapters_free(r->ch, r->count);
        free(r);
        return;
    }
    novel_chapters_free(s_ch, s_count);
    s_ch = r->ch;
    s_count = r->count;
    if (pod_fs_ready() && s_ref != NULL) {
        novel_book_toc_save(s_ref->source_id, s_ref->book_url, s_ch, s_count);
    }
    refresh_list();
    free(r);
}

static void fetch_job(void *arg)
{
    novel_book_ref_t *ref = (novel_book_ref_t *)arg;
    toc_res_t *r = (toc_res_t *)calloc(1, sizeof(*r));
    if (r != NULL) {
        novel_chapter_t *ch = NULL;
        int n = 0;
        if (novel_api_toc(ref->source_id, ref->book_url, &ch, &n) == ESP_OK) {
            r->ch = ch;
            r->count = n;
            lv_async_call(apply_cb, r);
        } else {
            free(r);
        }
    }
    free(ref);
    vTaskDelete(NULL);
}

static void open_reader(int index)
{
    novel_reader_arg_t *a = (novel_reader_arg_t *)calloc(1, sizeof(*a));
    if (a == NULL || s_ref == NULL) {
        free(a);
        return;
    }
    a->ref = *s_ref;
    a->index = index;
    a->page = 0;
    ui_page_open(app_novel_reader_desc(), a);
}

static void row_bind(lv_obj_t *row, uint32_t idx, void *ctx)
{
    (void)ctx;
    if ((int)idx < s_count) {
        char buf[192];
        if (s_ch[idx].is_volume) {
            snprintf(buf, sizeof(buf), "【卷】%s", s_ch[idx].name ? s_ch[idx].name : "");
        } else {
            snprintf(buf, sizeof(buf), "%s", s_ch[idx].name ? s_ch[idx].name : "(无标题)");
        }
        ui_vlist_set_text(row, buf, NULL);
        ui_vlist_row_set_highlight(row, (int)idx == s_current);
    }
}

static void row_click(uint32_t idx, void *ctx)
{
    (void)ctx;
    if ((int)idx < s_count) {
        open_reader((int)idx);
    }
}

static void toc_build(ui_page_t *page, void *arg)
{
    s_alive = true;
    s_ref = (novel_book_ref_t *)arg;
    s_ch = NULL;
    s_count = 0;
    s_current = 0;
    set_cache_root();
    if (s_ref != NULL) {
        novel_store_get_progress(s_ref->book_url, &s_current, NULL);
    }

    lv_obj_t *parent = ui_page_content(page);
    s_status = ui_label(parent, "加载目录…", ui_font_novel(), UI_COLOR_TEXT_2);
    lv_obj_set_pos(s_status, UI_PAGE_PAD_X, 4);

    lv_obj_t *body = lv_obj_create(parent);
    lv_obj_set_size(body, UI_SCREEN_W, UI_SCREEN_H - UI_HEADER_H - 32);
    lv_obj_set_pos(body, 0, 32);
    lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(body, 0, 0);
    lv_obj_set_style_radius(body, 0, 0);
    lv_obj_set_style_pad_all(body, 0, 0);
    lv_obj_set_style_pad_left(body, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(body, UI_PAGE_PAD_X, 0);
    lv_obj_remove_flag(body, LV_OBJ_FLAG_SCROLLABLE);

    s_list = ui_vlist_create(body, UI_SCREEN_W - 2 * UI_PAGE_PAD_X,
                             UI_SCREEN_H - UI_HEADER_H - 32, UI_LIST_PITCH, 0,
                             row_bind, row_click, NULL);
    ui_vlist_set_text_font(s_list, ui_font_novel());

    /* 缓存优先 */
    if (s_ref != NULL && novel_book_toc_load(s_ref->source_id, s_ref->book_url,
                                             &s_ch, &s_count) == 0) {
        refresh_list();
    }

    /* 进书后总是后台请求一次看更新 */
    novel_book_ref_t *ref = novel_ref_dup(s_ref);
    if (ref != NULL) {
        task_create_psram_stack(fetch_job, "novel_toc", 8192, ref, 4, NULL, 1);
    }
}

static void toc_exit(ui_page_t *page)
{
    (void)page;
    s_alive = false;
    novel_chapters_free(s_ch, s_count);
    s_ch = NULL;
    s_count = 0;
    s_list = NULL;
    s_status = NULL;
    s_ref = NULL;
}

static void toc_destroy(void *arg)
{
    free(arg);
}

static const ui_page_desc_t s_desc = {
    .id = "novel_toc",
    .title = "目录",
    .build = toc_build,
    .on_exit = toc_exit,
    .on_destroy = toc_destroy,
};

const ui_page_desc_t *app_novel_toc_desc(void)
{
    return &s_desc;
}
