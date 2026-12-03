/**
 * @file app_novel_search.c
 * @brief 搜索页：全部书源分片并发搜索，结果逐片增量追加到富行列表。
 */
#include "core/ui/apps/app_novel.h"
#include "core/ui/apps/app_novel_common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/api/pod_ui.h"
#include "core/api/pod_fs.h"
#include "core/ui/novel_cover_ui.h"
#include "core/ui/novel_ime.h"
#include "core/ui/novel_list.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_page.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"
#include "core/utils/task_psram.h"

#include "novel_api.h"
#include "novel_cache.h"
#include "novel_log.h"

#define CHUNK 4
#define WORKERS 6

static const char *TAG = "app_novel_search";

typedef struct {
    char kw[80];
    char **ids;
    int n;
    int total_chunks;
    volatile int next_chunk;
    volatile int done;
    volatile int found;
    volatile int stop;
} search_ctx_t;

static search_ctx_t *s_ctx;
static novel_search_hit_t *s_hits;
static int s_hits_n;
static novel_list_t *s_list;
static lv_obj_t *s_status;
static volatile bool s_alive;
static char s_last_kw[80];

static char *dupstr(const char *s)
{
    if (s == NULL) {
        return NULL;
    }
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p != NULL) {
        memcpy(p, s, n);
    }
    return p;
}

static void update_status(void)
{
    if (s_status == NULL || s_ctx == NULL) {
        return;
    }
    char b[96];
    if (s_ctx->done >= s_ctx->total_chunks) {
        snprintf(b, sizeof(b), "完成 · 共 %d 本", s_hits_n);
    } else {
        snprintf(b, sizeof(b), "搜索中 %d/%d · 已找到 %d 本", s_ctx->done,
                 s_ctx->total_chunks, s_hits_n);
    }
    lv_label_set_text(s_status, b);
}

static void status_cb(void *p)
{
    (void)p;
    if (s_alive) {
        update_status();
    }
}

typedef struct {
    search_ctx_t *ctx;
    novel_search_hit_t *hits;
    int n;
} batch_t;

static void append_cb(void *p)
{
    batch_t *b = (batch_t *)p;
    if (!s_alive || b->ctx != s_ctx) {
        novel_hits_free(b->hits, b->n);
        free(b);
        return;
    }
    novel_search_hit_t *na =
        (novel_search_hit_t *)realloc(s_hits, (size_t)(s_hits_n + b->n) * sizeof(*na));
    if (na == NULL) {
        novel_hits_free(b->hits, b->n);
        free(b);
        return;
    }
    s_hits = na;
    memcpy(&s_hits[s_hits_n], b->hits, (size_t)b->n * sizeof(*b->hits));
    s_hits_n += b->n;
    free(b->hits); /* 容器释放，字符串所有权已转移 */
    free(b);
    if (s_list != NULL) {
        novel_list_set_count(s_list, (uint32_t)s_hits_n);
    }
    update_status();
}

static void worker_job(void *arg)
{
    search_ctx_t *c = (search_ctx_t *)arg;
    for (;;) {
        if (c->stop) {
            break;
        }
        int idx = __atomic_fetch_add(&c->next_chunk, 1, __ATOMIC_SEQ_CST);
        if (idx >= c->total_chunks) {
            break;
        }
        int start = idx * CHUNK;
        int m = c->n - start;
        if (m <= 0) {
            break;
        }
        if (m > CHUNK) {
            m = CHUNK;
        }
        novel_search_hit_t *hits = NULL;
        int cnt = 0;
        novel_api_search(c->kw, (const char *const *)&c->ids[start], m, &hits, &cnt);
        if (cnt > 0 && hits != NULL) {
            batch_t *b = (batch_t *)malloc(sizeof(*b));
            if (b != NULL) {
                b->ctx = c;
                b->hits = hits;
                b->n = cnt;
                lv_async_call(append_cb, b);
            } else {
                novel_hits_free(hits, cnt);
            }
        } else {
            novel_hits_free(hits, cnt);
        }
        __atomic_fetch_add(&c->done, 1, __ATOMIC_SEQ_CST);
        lv_async_call(status_cb, NULL);
    }
    vTaskDelete(NULL);
}

static int source_score(const novel_source_t *s)
{
    int score = 0;
    if (s->status != NULL) {
        for (const char *p = s->status; *p; p++) {
            if (*p == '+') {
                score += 10;
            }
        }
    }
    if (s->name != NULL && strstr(s->name, "爱听小说") != NULL) {
        score += 1000;
    }
    return score;
}

static int source_cmp(const void *a, const void *b)
{
    const novel_source_t *sa = *(const novel_source_t *const *)a;
    const novel_source_t *sb = *(const novel_source_t *const *)b;
    return source_score(sb) - source_score(sa);
}

static bool source_is_text(const novel_source_t *s)
{
    if (!s->enabled) {
        return false;
    }
    if (s->type == NULL) {
        return true;
    }
    if (strstr(s->type, "audio") != NULL || strstr(s->type, "video") != NULL ||
        strstr(s->type, "image") != NULL) {
        return false;
    }
    return true;
}

static void manager_job(void *arg)
{
    char *kw = (char *)arg;
    novel_source_t *src = NULL;
    int sn = 0;
    if (novel_api_sources(&src, &sn) != ESP_OK) {
        lv_async_call(status_cb, NULL);
        free(kw);
        vTaskDelete(NULL);
        return;
    }
    search_ctx_t *c = (search_ctx_t *)calloc(1, sizeof(*c));
    if (c == NULL) {
        novel_sources_free(src, sn);
        free(kw);
        vTaskDelete(NULL);
        return;
    }
    snprintf(c->kw, sizeof(c->kw), "%s", kw);
    free(kw);
    c->ids = (char **)calloc((size_t)(sn > 0 ? sn : 1), sizeof(char *));
    c->n = 0;
    if (sn > 0) {
        const novel_source_t **cand =
            (const novel_source_t **)malloc((size_t)sn * sizeof(*cand));
        int cn = 0;
        if (cand != NULL) {
            for (int i = 0; i < sn; i++) {
                if (src[i].id != NULL && source_is_text(&src[i])) {
                    cand[cn++] = &src[i];
                }
            }
            qsort(cand, (size_t)cn, sizeof(*cand), source_cmp);
            for (int i = 0; i < cn; i++) {
                c->ids[c->n] = dupstr(cand[i]->id);
                if (c->ids[c->n] != NULL) {
                    c->n++;
                }
            }
            free(cand);
        }
        NOVEL_LOGI(TAG, "sources total=%d text=%d", sn, c->n);
    }
    novel_sources_free(src, sn);
    c->total_chunks = (c->n + CHUNK - 1) / CHUNK;
    if (c->total_chunks < 1) {
        c->total_chunks = 1;
    }
    s_ctx = c;
    NOVEL_LOGI(TAG, "search kw='%s' sources=%d chunks=%d workers=%d", c->kw, c->n,
               c->total_chunks, WORKERS);
    lv_async_call(status_cb, NULL);
    for (int w = 0; w < WORKERS; w++) {
        task_create_psram_stack(worker_job, "novel_sw", 12288, c, 4, NULL, 1);
    }
    vTaskDelete(NULL);
}

static void start_search(const char *kw)
{
    if (!s_alive || kw == NULL || kw[0] == '\0') {
        return;
    }
    snprintf(s_last_kw, sizeof(s_last_kw), "%s", kw);
    if (s_ctx != NULL) {
        s_ctx->stop = 1; /* 停掉上一轮（其上下文泄漏但不再使用，避免 UAF） */
    }
    novel_hits_free(s_hits, s_hits_n);
    s_hits = NULL;
    s_hits_n = 0;
    if (s_list != NULL) {
        novel_list_set_count(s_list, 0);
    }
    if (s_status != NULL) {
        lv_label_set_text(s_status, "搜索中…");
    }
    char *arg = dupstr(kw);
    if (arg != NULL) {
        task_create_psram_stack(manager_job, "novel_mgr", 8192, arg, 4, NULL, 1);
    }
}

static void on_input_done(const char *text, bool accepted, void *ctx)
{
    (void)ctx;
    if (accepted && text != NULL && text[0] != '\0') {
        start_search(text);
    }
}

static void open_input_cb(lv_event_t *e)
{
    (void)e;
    novel_ime_open("搜索书名/作者", "", 32, on_input_done, NULL);
}

static void row_bind(lv_obj_t *row, uint32_t idx, void *ctx)
{
    (void)ctx;
    if ((int)idx >= s_hits_n) {
        return;
    }
    novel_search_hit_t *h = &s_hits[idx];
    lv_obj_t *title = novel_list_row_title(row);
    lv_obj_t *sub = novel_list_row_sub(row);
    if (title != NULL) {
        lv_label_set_text(title, h->title ? h->title : "(无标题)");
    }
    if (sub != NULL) {
        char b[160];
        snprintf(b, sizeof(b), "%s%s%s", h->author ? h->author : "",
                 h->last_chapter ? " · " : "",
                 h->last_chapter ? h->last_chapter : "");
        lv_label_set_text(sub, b);
    }
    if (h->cover_url != NULL) {
        novel_cover_ui_request(novel_list_row_cover(row), h->cover_url);
    }
}

static void row_click(uint32_t idx, void *ctx)
{
    (void)ctx;
    if ((int)idx < s_hits_n) {
        novel_book_ref_t *r = novel_ref_new(s_hits[idx].source_id, s_hits[idx].url,
                                            s_hits[idx].title);
        if (r != NULL) {
            ui_page_open(app_novel_detail_desc(), r);
        }
    }
}

static void search_build(ui_page_t *page, void *arg)
{
    (void)arg;
    s_alive = true;
    s_hits = NULL;
    s_hits_n = 0;
    if (pod_fs_ready()) {
        char p[80];
        snprintf(p, sizeof(p), "%s/novel", pod_fs_root());
        novel_cache_set_root(p);
    }

    lv_obj_t *parent = ui_page_content(page);

    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_set_size(bar, UI_SCREEN_W - 2 * UI_PAGE_PAD_X, 44);
    lv_obj_set_pos(bar, UI_PAGE_PAD_X, 4);
    lv_obj_set_style_bg_color(bar, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(bar, 22, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_pad_left(bar, 16, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    ui_label(bar, "搜索书名/作者", ui_font_novel(), UI_COLOR_TEXT_3);
    ui_clickable_bind(bar, open_input_cb);

    s_status = ui_label(parent, "点上方输入关键词，搜索全部书源", ui_font_novel(),
                        UI_COLOR_TEXT_2);
    lv_obj_set_pos(s_status, UI_PAGE_PAD_X, 56);

    lv_obj_t *body = lv_obj_create(parent);
    lv_obj_set_size(body, UI_SCREEN_W, UI_SCREEN_H - UI_HEADER_H - 72);
    lv_obj_set_pos(body, 0, 72);
    lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(body, 0, 0);
    lv_obj_set_style_radius(body, 0, 0);
    lv_obj_set_style_pad_all(body, 0, 0);
    lv_obj_set_style_pad_left(body, UI_PAGE_PAD_X, 0);
    lv_obj_set_style_pad_right(body, UI_PAGE_PAD_X, 0);
    lv_obj_remove_flag(body, LV_OBJ_FLAG_SCROLLABLE);

    s_list = novel_list_create(body, UI_SCREEN_W - 2 * UI_PAGE_PAD_X,
                               UI_SCREEN_H - UI_HEADER_H - 72, 100, 0, row_bind,
                               row_click, NULL);
}

static void search_exit(ui_page_t *page)
{
    (void)page;
    s_alive = false;
    if (s_ctx != NULL) {
        s_ctx->stop = 1;
        s_ctx = NULL;
    }
    novel_hits_free(s_hits, s_hits_n);
    s_hits = NULL;
    s_hits_n = 0;
    s_list = NULL;
    s_status = NULL;
}

static void search_pause(ui_page_t *page)
{
    (void)page;
    if (s_ctx != NULL) {
        s_ctx->stop = 1; /* 进详情前停掉搜索，把带宽让给详情/封面 */
        NOVEL_LOGI(TAG, "search paused");
    }
}

static void search_resume(ui_page_t *page)
{
    (void)page;
    if (s_last_kw[0] != '\0') {
        NOVEL_LOGI(TAG, "search resume '%s'", s_last_kw);
        start_search(s_last_kw);
    }
}

static const ui_page_desc_t s_desc = {
    .id = "novel_search",
    .title = "搜索",
    .build = search_build,
    .on_resume = search_resume,
    .on_pause = search_pause,
    .on_exit = search_exit,
};

const ui_page_desc_t *app_novel_search_desc(void)
{
    return &s_desc;
}
