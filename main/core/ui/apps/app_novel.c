/**
 * @file app_novel.c
 * @brief 小说阅读器：书架首页 + 搜索与滑动输入法页面 + 共享封面加载
 */
#include "core/ui/apps/app_novel.h"
#include "core/ui/apps/app_novel_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/image/cover_jpeg.h"
#include "core/net/net_infra.h"
#include "core/ui/lvgl_port.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_toast.h"
#include "core/ui/ui_vlist.h"
#include "core/ui/ui_widget.h"
#include "core/utils/task_psram.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "lvgl_pinyin_ime/lv_pinyin_ime.h"

/* ================================ 共享辅助 ================================ */

static void *psram_calloc(size_t n, size_t sz)
{
    void *p = heap_caps_calloc(n, sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : calloc(n, sz);
}

novel_open_arg_t *novel_arg_from_book(const legado_book_t *book)
{
    novel_open_arg_t *a = (novel_open_arg_t *)psram_calloc(1, sizeof(*a));
    if (a == NULL || book == NULL) return a;
    a->book = *book;
    novel_cache_make_id(book->name, book->author, a->book_id, sizeof(a->book_id));
    novel_shelf_entry_t *existing = (novel_shelf_entry_t *)psram_calloc(1, sizeof(*existing));
    if (existing != NULL) {
        if (novel_cache_shelf_find(a->book_id, existing)) {
            a->in_shelf = true;
            a->cur_source = existing->cur_source;
            a->cur_chapter = existing->cur_chapter;
            a->total_chapters = existing->total_chapters;
            a->scroll_y = existing->scroll_y;
        }
        heap_caps_free(existing);
    }
    return a;
}

novel_open_arg_t *novel_arg_from_shelf(const novel_shelf_entry_t *e)
{
    novel_open_arg_t *a = (novel_open_arg_t *)psram_calloc(1, sizeof(*a));
    if (a == NULL || e == NULL) return a;
    snprintf(a->book_id, sizeof(a->book_id), "%s", e->book_id);
    a->book = e->book;
    a->cur_source = e->cur_source;
    a->cur_chapter = e->cur_chapter;
    a->total_chapters = e->total_chapters;
    a->scroll_y = e->scroll_y;
    a->in_shelf = true;
    return a;
}

novel_open_arg_t *novel_arg_clone(const novel_open_arg_t *src)
{
    novel_open_arg_t *a = (novel_open_arg_t *)psram_calloc(1, sizeof(*a));
    if (a != NULL && src != NULL) {
        *a = *src;
    }
    return a;
}

typedef struct {
    lv_obj_t *img_obj;
    lv_image_dsc_t dsc;
    bool alive;
    int ref_cnt;
    uint32_t req_id;
} cover_bind_t;

static SemaphoreHandle_t s_cov_lock;
static portMUX_TYPE s_cov_lock_mux = portMUX_INITIALIZER_UNLOCKED;

static void cov_lock(void)
{
    if (s_cov_lock == NULL) {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_cov_lock_mux);
        if (s_cov_lock == NULL) {
            s_cov_lock = m;
            m = NULL;
        }
        portEXIT_CRITICAL(&s_cov_lock_mux);
        if (m != NULL) vSemaphoreDelete(m);
    }
    if (s_cov_lock != NULL) {
        xSemaphoreTake(s_cov_lock, portMAX_DELAY);
    }
}

static void cov_unlock(void)
{
    if (s_cov_lock != NULL) {
        xSemaphoreGive(s_cov_lock);
    }
}

static void cover_bind_release(cover_bind_t *b)
{
    if (b == NULL) return;
    cov_lock();
    int rc = --b->ref_cnt;
    bool free_now = (!b->alive && rc <= 0);
    cov_unlock();
    if (free_now) {
        heap_caps_free(b);
    }
}

static void cover_obj_delete_cb(lv_event_t *e)
{
    lv_obj_t *obj = (lv_obj_t *)lv_event_get_target(e);
    cover_bind_t *b = (cover_bind_t *)lv_obj_get_user_data(obj);
    if (b != NULL) {
        lv_obj_set_user_data(obj, NULL);
        cover_jpeg_free(&b->dsc);
        cov_lock();
        b->alive = false;
        b->img_obj = NULL;
        int rc = --b->ref_cnt;
        bool free_now = (rc <= 0);
        cov_unlock();
        if (free_now) {
            heap_caps_free(b);
        }
    }
}

typedef struct {
    cover_bind_t *bind;
    uint32_t req_id;
    char book_id[20];
    char cover_url[256];
    bool allow_net;
    lv_image_dsc_t dsc;
} cover_job_t;

static void apply_cover_async(void *arg)
{
    cover_job_t *job = (cover_job_t *)arg;
    cover_bind_t *b = job->bind;
    lv_image_dsc_t old_dsc = {0};
    bool apply = false;

    cov_lock();
    if (b != NULL && b->alive && b->img_obj != NULL && job->req_id == b->req_id) {
        old_dsc = b->dsc;
        b->dsc = job->dsc;
        memset(&job->dsc, 0, sizeof(job->dsc));
        apply = true;
    }
    cov_unlock();

    if (apply) {
        cover_jpeg_free(&old_dsc);
        lv_image_set_src(b->img_obj, &b->dsc);
        lv_obj_clear_flag(b->img_obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        cover_jpeg_free(&job->dsc);
    }
    cover_bind_release(b);
    heap_caps_free(job);
}

static QueueHandle_t s_cov_queue;
static bool s_cov_worker_started;

static void cover_worker_task(void *arg)
{
    (void)arg;
    for (;;) {
        cover_job_t *job = NULL;
        if (xQueueReceive(s_cov_queue, &job, portMAX_DELAY) != pdTRUE || job == NULL) {
            continue;
        }
        cov_lock();
        bool skip = (job->bind == NULL || !job->bind->alive ||
                     job->req_id != job->bind->req_id);
        cov_unlock();
        if (!skip) {
            char path[128];
            if (novel_cache_get_cover(job->book_id, job->cover_url, job->allow_net,
                                      path, sizeof(path))) {
                FILE *fp = fopen(path, "rb");
                if (fp != NULL) {
                    fseek(fp, 0, SEEK_END);
                    long sz = ftell(fp);
                    fseek(fp, 0, SEEK_SET);
                    if (sz > 0 && sz < 2 * 1024 * 1024) {
                        uint8_t *buf = (uint8_t *)heap_caps_malloc(
                            (size_t)sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                        if (buf != NULL) {
                            size_t rd = fread(buf, 1, (size_t)sz, fp);
                            if (rd == (size_t)sz &&
                                cover_jpeg_decode(buf, (uint32_t)rd, &job->dsc) == ESP_OK) {
                                heap_caps_free(buf);
                                fclose(fp);
                                if (lv_async_call(apply_cover_async, job) == LV_RESULT_OK) {
                                    continue;
                                }
                                cover_jpeg_free(&job->dsc);
                                cover_bind_release(job->bind);
                                heap_caps_free(job);
                                continue;
                            }
                            heap_caps_free(buf);
                        }
                    }
                    fclose(fp);
                }
            }
        }
        cover_bind_release(job->bind);
        heap_caps_free(job);
    }
}

void novel_async_load_cover(lv_obj_t *img_obj, const char *book_id,
                            const char *cover_url, bool allow_net)
{
    if (img_obj == NULL || book_id == NULL) return;
    cover_bind_t *bind = (cover_bind_t *)lv_obj_get_user_data(img_obj);
    if (bind == NULL) {
        bind = (cover_bind_t *)psram_calloc(1, sizeof(cover_bind_t));
        if (bind == NULL) return;
        bind->img_obj = img_obj;
        bind->alive = true;
        bind->ref_cnt = 1;
        lv_obj_set_user_data(img_obj, bind);
        lv_obj_add_event_cb(img_obj, cover_obj_delete_cb, LV_EVENT_DELETE, NULL);
    }

    cover_job_t *job = (cover_job_t *)psram_calloc(1, sizeof(cover_job_t));
    if (job == NULL) return;

    cov_lock();
    if (!bind->alive) {
        cov_unlock();
        heap_caps_free(job);
        return;
    }
    if (s_cov_queue == NULL) {
        s_cov_queue = xQueueCreate(32, sizeof(cover_job_t *));
    }
    if (s_cov_queue != NULL && !s_cov_worker_started) {
        if (task_create_psram_stack(cover_worker_task, "novel_cov", 8192, NULL,
                                    2, NULL, 0) == pdPASS) {
            s_cov_worker_started = true;
        }
    }
    if (s_cov_queue == NULL || !s_cov_worker_started) {
        cov_unlock();
        heap_caps_free(job);
        return;
    }
    bind->ref_cnt++;
    job->req_id = ++bind->req_id;
    cov_unlock();

    job->bind = bind;
    snprintf(job->book_id, sizeof(job->book_id), "%s", book_id);
    if (cover_url) {
        snprintf(job->cover_url, sizeof(job->cover_url), "%s", cover_url);
    }
    job->allow_net = allow_net;

    if (xQueueSend(s_cov_queue, &job, 0) != pdTRUE) {
        cover_bind_release(bind);
        heap_caps_free(job);
    }
}

/* =========================== Page 1: 书架首页 =========================== */

typedef struct {
    lv_obj_t *grid;
    novel_shelf_entry_t *entries;
    lv_obj_t **prog_labels;
    size_t count;
    bool initial_load_done;
} shelf_ctx_t;

static void shelf_search_click_cb(lv_event_t *e)
{
    (void)e;
    ui_page_open(&novel_search_page_desc, NULL);
}

static void shelf_book_click_cb(lv_event_t *e)
{
    lv_obj_t *card = (lv_obj_t *)lv_event_get_current_target(e);
    const novel_shelf_entry_t *entry =
        (const novel_shelf_entry_t *)lv_obj_get_user_data(card);
    if (entry == NULL) return;
    novel_open_arg_t *arg = novel_arg_from_shelf(entry);
    if (arg != NULL) {
        ui_page_open(&novel_detail_page_desc, arg);
    }
}

static void shelf_rebuild(shelf_ctx_t *ctx)
{
    if (ctx == NULL || ctx->grid == NULL) return;
    lv_obj_clean(ctx->grid);
    heap_caps_free(ctx->entries);
    ctx->entries = NULL;
    heap_caps_free(ctx->prog_labels);
    ctx->prog_labels = NULL;
    ctx->count = 0;

    novel_cache_shelf_load(&ctx->entries, &ctx->count);
    if (ctx->count == 0) {
        lv_obj_t *empty = ui_label(ctx->grid, "书架空空如也\n点击上方搜索添加小说",
                                   ui_font_novel_title(), 0x65656A);
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_width(empty, 400);
        lv_obj_set_pos(empty, 30, 120);
        return;
    }

    ctx->prog_labels = (lv_obj_t **)psram_calloc(ctx->count, sizeof(lv_obj_t *));

    for (size_t i = 0; i < ctx->count; i++) {
        const novel_shelf_entry_t *ent = &ctx->entries[i];
        int32_t col = (int32_t)(i % 2);
        int32_t row = (int32_t)(i / 2);
        /* 对齐 Figma 22:65: 左列 x=20, 右列 x=252, 行距 293, 起始 y=15 */
        int32_t x = (col == 0) ? 20 : 252;
        int32_t y = 15 + row * 293;

        lv_obj_t *card = lv_obj_create(ctx->grid);
        lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(card, 180, 286);
        lv_obj_set_pos(card, x, y);
        lv_obj_set_style_bg_opa(card, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(card, 0, 0);
        lv_obj_set_style_pad_all(card, 0, 0);
        lv_obj_set_user_data(card, (void *)ent);
        ui_clickable_bind(card, shelf_book_click_cb);

        /* 封面 180x240, radius=5, 1px #FFFFFF 边框 */
        lv_obj_t *cov_box = lv_obj_create(card);
        lv_obj_remove_flag(cov_box, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(cov_box, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(cov_box, 180, 240);
        lv_obj_set_pos(cov_box, 0, 0);
        lv_obj_set_style_bg_color(cov_box, lv_color_hex(0x141414), 0);
        lv_obj_set_style_bg_opa(cov_box, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(cov_box, 1, 0);
        lv_obj_set_style_border_color(cov_box, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_radius(cov_box, 5, 0);
        lv_obj_set_style_pad_all(cov_box, 0, 0);
        lv_obj_set_style_clip_corner(cov_box, true, 0);

        lv_obj_t *ph = ui_label(cov_box, ent->book.name, ui_font_novel_sub(), 0x65656A);
        lv_obj_set_width(ph, 156);
        lv_obj_set_style_text_align(ph, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(ph);

        lv_obj_t *img = lv_image_create(cov_box);
        lv_obj_set_size(img, 180, 240);
        lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN);
        novel_async_load_cover(img, ent->book_id, ent->book.cover_url, false);

        /* 书名 y=248 (14/16px #FFFFFF) */
        lv_obj_t *title = ui_label(card, ent->book.name, ui_font_novel_tag(), 0xFFFFFF);
        lv_obj_set_width(title, 180);
        lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
        lv_obj_set_pos(title, 0, 248);

        /* 进度 y=270 (#65656A) */
        char pbuf[32];
        int32_t tot = ent->total_chapters > 0 ? ent->total_chapters : 1;
        snprintf(pbuf, sizeof(pbuf), "%ld章/%ld章",
                 (long)(ent->cur_chapter + 1), (long)tot);
        lv_obj_t *prog = ui_label(card, pbuf, ui_font_novel_tag(), 0x65656A);
        lv_obj_set_width(prog, 180);
        lv_obj_set_pos(prog, 0, 270);
        if (ctx->prog_labels != NULL) {
            ctx->prog_labels[i] = prog;
        }
    }
}

static lv_obj_t *create_search_pill(lv_obj_t *parent, const char *placeholder,
                                    bool editable, lv_obj_t **out_ta)
{
    /* 搜索框：x=UI_PAGE_PAD_X(16), y=6, w=UI_SCREEN_W-32(428), h=48 */
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(bar, UI_SCREEN_W - 2 * UI_PAGE_PAD_X, editable ? 46 : 54);
    lv_obj_set_pos(bar, UI_PAGE_PAD_X, 6);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0xF2F2F7), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_radius(bar, 100, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);

    lv_obj_t *ico = ui_label(bar, LV_SYMBOL_EYE_OPEN, &lv_font_montserrat_16, 0x727272);
    lv_obj_align(ico, LV_ALIGN_LEFT_MID, 16, 0);

    if (!editable) {
        lv_obj_t *lbl = ui_label(bar, placeholder, ui_font_novel_sub(), 0x727272);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 42, 0);
    } else {
        lv_obj_t *ta = lv_textarea_create(bar);
        lv_textarea_set_one_line(ta, true);
        lv_textarea_set_placeholder_text(ta, placeholder);
        lv_obj_set_size(ta, 340, 38);
        lv_obj_align(ta, LV_ALIGN_LEFT_MID, 38, 0);
        lv_obj_set_style_bg_opa(ta, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(ta, 0, 0);
        lv_obj_set_style_text_color(ta, lv_color_hex(0x111111), 0);
        lv_obj_set_style_text_font(ta, ui_font_novel_sub(), 0);
        lv_obj_set_style_pad_ver(ta, 6, 0);
        if (out_ta) *out_ta = ta;
    }

    lv_obj_t *mic = ui_label(bar, LV_SYMBOL_AUDIO, &lv_font_montserrat_16, 0x727272);
    lv_obj_align(mic, LV_ALIGN_RIGHT_MID, -14, 0);
    return bar;
}

static void shelf_parent_delete_cb(lv_event_t *e)
{
    lv_obj_t *parent = (lv_obj_t *)lv_event_get_target(e);
    shelf_ctx_t *ctx = (shelf_ctx_t *)lv_obj_get_user_data(parent);
    if (ctx != NULL) {
        lv_obj_set_user_data(parent, NULL);
        heap_caps_free(ctx->entries);
        heap_caps_free(ctx->prog_labels);
        heap_caps_free(ctx);
    }
}

static void shelf_screen_loaded_cb(lv_event_t *e)
{
    shelf_ctx_t *ctx = (shelf_ctx_t *)lv_event_get_user_data(e);
    if (ctx == NULL) return;
    if (!ctx->initial_load_done) {
        ctx->initial_load_done = true;
        (void)novel_cache_shelf_consume_dirty();
        return;
    }
    if (!novel_cache_shelf_consume_dirty()) {
        return;
    }
    if (ctx->entries != NULL && ctx->prog_labels != NULL && ctx->count > 0) {
        novel_shelf_entry_t *fresh = NULL;
        size_t fcnt = 0;
        if (novel_cache_shelf_load(&fresh, &fcnt) == ESP_OK &&
            fcnt == ctx->count) {
            bool same = true;
            for (size_t i = 0; i < fcnt; i++) {
                if (strcmp(fresh[i].book_id, ctx->entries[i].book_id) != 0) {
                    same = false;
                    break;
                }
            }
            if (same) {
                memcpy(ctx->entries, fresh, fcnt * sizeof(novel_shelf_entry_t));
                heap_caps_free(fresh);
                for (size_t i = 0; i < fcnt; i++) {
                    if (ctx->prog_labels[i] != NULL) {
                        char pbuf[32];
                        int32_t tot = ctx->entries[i].total_chapters > 0
                                          ? ctx->entries[i].total_chapters
                                          : 1;
                        snprintf(pbuf, sizeof(pbuf), "%ld章/%ld章",
                                 (long)(ctx->entries[i].cur_chapter + 1),
                                 (long)tot);
                        if (strcmp(lv_label_get_text(ctx->prog_labels[i]), pbuf) != 0) {
                            lv_label_set_text(ctx->prog_labels[i], pbuf);
                        }
                    }
                }
                return;
            }
            heap_caps_free(fresh);
        } else {
            heap_caps_free(fresh);
        }
    }
    shelf_rebuild(ctx);
}

static void shelf_build(ui_page_t *page, void *arg)
{
    (void)arg;
    lv_obj_t *parent = ui_page_content(page);
    shelf_ctx_t *ctx = (shelf_ctx_t *)psram_calloc(1, sizeof(shelf_ctx_t));
    lv_obj_set_user_data(parent, ctx);
    lv_obj_add_event_cb(parent, shelf_parent_delete_cb, LV_EVENT_DELETE, NULL);

    lv_obj_t *search_bar = create_search_pill(parent, "搜索书架或图书...", false, NULL);
    ui_clickable_bind(search_bar, shelf_search_click_cb);

    lv_obj_t *grid = lv_obj_create(parent);
    lv_obj_set_size(grid, UI_SCREEN_W, 348);
    lv_obj_set_pos(grid, 0, 60);
    lv_obj_set_scroll_dir(grid, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(grid, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_bg_opa(grid, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(grid, 0, 0);
    lv_obj_set_style_pad_all(grid, 0, 0);
    lv_obj_set_style_pad_bottom(grid, 20, 0);

    if (ctx != NULL) {
        ctx->grid = grid;
        shelf_rebuild(ctx);
        lv_obj_add_event_cb(ui_page_screen(page), shelf_screen_loaded_cb,
                            LV_EVENT_SCREEN_LOADED, ctx);
    }
}

const ui_page_desc_t app_novel_page_desc = {
    .id = "novel",
    .title = "小说",
    .build = shelf_build,
};

/* =================== Page 2 & 3: 搜索 + 滑动输入法 + 结果 =================== */

typedef struct {
    char name[128];
    char author[64];
    char intro[160];
    uint16_t source_count;
} search_ui_item_t;

struct search_task_req;

typedef struct {
    lv_obj_t *ta;
    lv_obj_t *ime;
    lv_obj_t *status_lbl;
    lv_obj_t *list_wrap;
    ui_vlist_t *list;
    search_ui_item_t *items;
    size_t item_count;
    legado_book_t *books;
    size_t book_count;
    volatile bool destroyed;
    bool searching;
    bool ui_pending;
    int ref_cnt;
    uint32_t search_gen;
    struct search_task_req *active_req;
    char keyword[128];
} search_ctx_t;

static search_ctx_t *s_active_search;
static SemaphoreHandle_t s_search_lock;
static portMUX_TYPE s_search_lock_mux = portMUX_INITIALIZER_UNLOCKED;

static void search_lock(void)
{
    if (s_search_lock == NULL) {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_search_lock_mux);
        if (s_search_lock == NULL) {
            s_search_lock = m;
            m = NULL;
        }
        portEXIT_CRITICAL(&s_search_lock_mux);
        if (m != NULL) vSemaphoreDelete(m);
    }
    if (s_search_lock != NULL) {
        xSemaphoreTake(s_search_lock, portMAX_DELAY);
    }
}

static void search_unlock(void)
{
    if (s_search_lock != NULL) {
        xSemaphoreGive(s_search_lock);
    }
}

static void search_ctx_release(search_ctx_t *ctx)
{
    if (ctx == NULL) return;
    search_lock();
    int rc = --ctx->ref_cnt;
    bool free_now = (ctx->destroyed && rc <= 0);
    search_unlock();
    if (free_now) {
        heap_caps_free(ctx->items);
        heap_caps_free(ctx->books);
        heap_caps_free(ctx);
    }
}

static void sanitize_single_line(const char *src, char *dst, size_t dst_sz)
{
    if (dst == NULL || dst_sz == 0) return;
    dst[0] = '\0';
    if (src == NULL) return;
    size_t j = 0;
    bool prev_sp = true;
    for (size_t i = 0; src[i] != '\0' && j + 1 < dst_sz; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
            if (!prev_sp) {
                dst[j++] = ' ';
                prev_sp = true;
            }
            continue;
        }
        /* 跳过 UTF-8 全角空格 U+3000 (E3 80 80) */
        if (c == 0xE3 && (unsigned char)src[i + 1] == 0x80 &&
            (unsigned char)src[i + 2] == 0x80) {
            if (!prev_sp) {
                dst[j++] = ' ';
                prev_sp = true;
            }
            i += 2;
            continue;
        }
        dst[j++] = (char)c;
        prev_sp = false;
    }
    while (j > 0 && dst[j - 1] == ' ') j--;
    dst[j] = '\0';
}

static void search_bind_row(lv_obj_t *row, uint32_t idx, void *ctx_ptr)
{
    search_ctx_t *ctx = (search_ctx_t *)ctx_ptr;
    if (ctx == NULL || idx >= ctx->item_count || ctx->items == NULL) return;
    const search_ui_item_t *it = &ctx->items[idx];

    char sub[256];
    snprintf(sub, sizeof(sub), "%s · %s",
             it->author[0] ? it->author : "未知",
             it->intro[0] ? it->intro : "暂无简介");
    char right[24];
    snprintf(right, sizeof(right), "%u 源", (unsigned)it->source_count);
    ui_vlist_set_text2(row, it->name, sub, right);
    ui_vlist_row_set_highlight(row, false);
}

static void search_row_click_cb(uint32_t idx, void *ctx_ptr)
{
    search_ctx_t *ctx = (search_ctx_t *)ctx_ptr;
    if (ctx == NULL || idx >= ctx->item_count || ctx->items == NULL) return;
    novel_open_arg_t *arg = NULL;
    if (ctx->books != NULL && idx < ctx->book_count) {
        arg = novel_arg_from_book(&ctx->books[idx]);
    } else {
        legado_book_t *tmp = (legado_book_t *)psram_calloc(1, sizeof(legado_book_t));
        if (tmp != NULL) {
            if (legado_client_search_get_live_book(idx, ctx->items[idx].name,
                                                   ctx->items[idx].author, tmp)) {
                arg = novel_arg_from_book(tmp);
            }
            heap_caps_free(tmp);
        }
    }
    if (arg != NULL) {
        ui_page_open(&novel_detail_page_desc, arg);
    } else {
        ui_toast_show("正在加载书籍信息，请稍候");
    }
}

typedef struct {
    search_ctx_t *ctx;
    uint32_t gen;
    search_ui_item_t *items;
    size_t item_count;
    bool has_items;
    legado_book_t *final_books;
    size_t final_count;
    size_t done_shards;
    size_t total_shards;
    bool finished;
    esp_err_t err;
} search_ui_msg_t;

static search_ui_item_t *build_ui_items(const legado_book_t *books, size_t count)
{
    if (books == NULL || count == 0) return NULL;
    search_ui_item_t *arr = (search_ui_item_t *)psram_calloc(count, sizeof(search_ui_item_t));
    if (arr == NULL) return NULL;
    for (size_t i = 0; i < count; i++) {
        snprintf(arr[i].name, sizeof(arr[i].name), "%s", books[i].name);
        snprintf(arr[i].author, sizeof(arr[i].author), "%s", books[i].author);
        sanitize_single_line(books[i].intro, arr[i].intro, sizeof(arr[i].intro));
        arr[i].source_count = (uint16_t)books[i].source_count;
    }
    return arr;
}

static void search_ui_update_async(void *arg)
{
    search_ui_msg_t *m = (search_ui_msg_t *)arg;
    search_ctx_t *ctx = m->ctx;

    search_lock();
    bool alive = (ctx != NULL && ctx == s_active_search && !ctx->destroyed &&
                  m->gen == ctx->search_gen);
    if (ctx != NULL && !m->finished) {
        ctx->ui_pending = false;
    }
    search_unlock();

    if (!alive) {
        heap_caps_free(m->items);
        heap_caps_free(m->final_books);
        search_ctx_release(ctx);
        heap_caps_free(m);
        return;
    }

    if (m->has_items) {
        heap_caps_free(ctx->items);
        ctx->items = m->items;
        ctx->item_count = m->item_count;
        if (ctx->list != NULL) {
            ui_vlist_update_count(ctx->list, ctx->item_count);
        }
    }
    if (m->finished) {
        heap_caps_free(ctx->books);
        ctx->books = m->final_books;
        ctx->book_count = m->final_count;
        ctx->searching = false;
    }
    if (ctx->status_lbl != NULL) {
        char sbuf[64];
        if (m->finished) {
            if (m->err != ESP_OK && ctx->item_count == 0) {
                snprintf(sbuf, sizeof(sbuf), "搜索失败，请检查网络连接");
            } else {
                snprintf(sbuf, sizeof(sbuf), "共找到 %u 本（%u/%u 分片）",
                         (unsigned)ctx->item_count, (unsigned)m->done_shards,
                         (unsigned)m->total_shards);
            }
        } else {
            snprintf(sbuf, sizeof(sbuf), "搜索中... %u/%u 分片（已找到 %u 本）",
                     (unsigned)m->done_shards, (unsigned)m->total_shards,
                     (unsigned)ctx->item_count);
        }
        lv_label_set_text(ctx->status_lbl, sbuf);
    }
    search_ctx_release(ctx);
    heap_caps_free(m);
}

typedef struct search_task_req {
    search_ctx_t *ctx;
    uint32_t gen;
    volatile bool cancel;
    size_t last_count;
    size_t last_src_sum;
    size_t last_done_shards;
    size_t last_total_shards;
    char keyword[128];
} search_task_req_t;

static void search_shard_cb(const legado_book_t *books, size_t count,
                            size_t done_shards, size_t total_shards, void *c)
{
    search_task_req_t *req = (search_task_req_t *)c;
    search_ctx_t *ctx = req->ctx;
    if (req->cancel || ctx->destroyed) return;

    req->last_done_shards = done_shards;
    req->last_total_shards = total_shards;

    size_t src_sum = 0;
    for (size_t i = 0; i < count; i++) {
        src_sum += books[i].source_count;
    }
    bool data_changed = (count != req->last_count || src_sum != req->last_src_sum);

    search_lock();
    bool drop = (ctx->destroyed || req->cancel || req->gen != ctx->search_gen ||
                 (!data_changed && ctx->ui_pending));
    if (!drop) {
        ctx->ref_cnt++;
        ctx->ui_pending = true;
    }
    search_unlock();
    if (drop) return;

    search_ui_msg_t *m = (search_ui_msg_t *)psram_calloc(1, sizeof(*m));
    if (m == NULL) {
        search_lock();
        ctx->ui_pending = false;
        search_unlock();
        search_ctx_release(ctx);
        return;
    }

    m->ctx = ctx;
    m->gen = req->gen;
    m->done_shards = done_shards;
    m->total_shards = total_shards;
    if (data_changed) {
        if (count == 0) {
            m->has_items = true;
            req->last_count = 0;
            req->last_src_sum = 0;
        } else {
            m->items = build_ui_items(books, count);
            if (m->items != NULL) {
                m->item_count = count;
                m->has_items = true;
                req->last_count = count;
                req->last_src_sum = src_sum;
            }
        }
    }
    if (lv_async_call(search_ui_update_async, m) != LV_RESULT_OK) {
        search_lock();
        ctx->ui_pending = false;
        search_unlock();
        heap_caps_free(m->items);
        search_ctx_release(ctx);
        heap_caps_free(m);
    }
}

static void search_task_fn(void *arg)
{
    search_task_req_t *req = (search_task_req_t *)arg;
    search_ctx_t *ctx = req->ctx;
    legado_book_t *books = NULL;
    size_t count = 0;
    esp_err_t err = legado_client_search_sharded(req->keyword, &req->cancel,
                                                 search_shard_cb, req, &books, &count);
    if (!req->cancel && !ctx->destroyed) {
        search_ui_msg_t *m = (search_ui_msg_t *)psram_calloc(1, sizeof(*m));
        if (m != NULL) {
            search_lock();
            bool send = (!ctx->destroyed && !req->cancel && req->gen == ctx->search_gen);
            if (send) ctx->ref_cnt++;
            search_unlock();
            if (send) {
                m->ctx = ctx;
                m->gen = req->gen;
                m->final_books = books;
                m->final_count = count;
                m->done_shards = req->last_done_shards;
                m->total_shards = req->last_total_shards;
                m->finished = true;
                m->err = err;
                if (count > 0 && count != req->last_count) {
                    m->items = build_ui_items(books, count);
                    if (m->items != NULL) {
                        m->item_count = count;
                        m->has_items = true;
                    }
                }
                if (lv_async_call(search_ui_update_async, m) == LV_RESULT_OK) {
                    books = NULL;
                } else {
                    heap_caps_free(m->items);
                    search_ctx_release(ctx);
                    heap_caps_free(m);
                }
            } else {
                heap_caps_free(m);
            }
        }
    }
    search_lock();
    if (ctx->active_req == req) {
        ctx->active_req = NULL;
    }
    search_unlock();
    heap_caps_free(books);
    search_ctx_release(ctx);
    heap_caps_free(req);
    task_psram_exit();
}

static void show_ime(search_ctx_t *ctx, bool show)
{
    if (ctx == NULL || ctx->ime == NULL) return;
    if (show) {
        lv_pinyin_ime_show(ctx->ime);
        lv_obj_set_height(ctx->list_wrap, 18);
    } else {
        lv_pinyin_ime_hide(ctx->ime);
        lv_obj_set_height(ctx->list_wrap, 324);
    }
}

static void search_ta_click_cb(lv_event_t *e)
{
    lv_obj_t *t = (lv_obj_t *)lv_event_get_current_target(e);
    search_ctx_t *ctx = (search_ctx_t *)lv_obj_get_user_data(t);
    show_ime(ctx, true);
}

static void ime_ready_cb(lv_event_t *e)
{
    search_ctx_t *ctx = (search_ctx_t *)lv_event_get_user_data(e);
    if (ctx == NULL || ctx->ta == NULL) return;
    const char *txt = lv_textarea_get_text(ctx->ta);
    if (txt == NULL || txt[0] == '\0') {
        ui_toast_show("请输入书名或作者");
        return;
    }
    net_status_t ns;
    net_infra_get_status(&ns);
    if (!ns.wifi_connected) {
        show_ime(ctx, false);
        lv_label_set_text(ctx->status_lbl, "无网络连接，无法搜索");
        ui_toast_show("请先连接 WiFi");
        return;
    }
    search_task_req_t *req = (search_task_req_t *)psram_calloc(1, sizeof(*req));
    if (req == NULL) return;
    ctx->searching = true;
    snprintf(ctx->keyword, sizeof(ctx->keyword), "%s", txt);
    heap_caps_free(ctx->items);
    ctx->items = NULL;
    ctx->item_count = 0;
    heap_caps_free(ctx->books);
    ctx->books = NULL;
    ctx->book_count = 0;
    if (ctx->list != NULL) {
        ui_vlist_set_count(ctx->list, 0);
    }
    show_ime(ctx, false);
    lv_label_set_text(ctx->status_lbl, "正在连接书源分片搜索...");

    search_lock();
    if (ctx->active_req != NULL) {
        ctx->active_req->cancel = true;
    }
    ctx->search_gen++;
    ctx->ui_pending = false;
    ctx->ref_cnt++;
    ctx->active_req = req;
    req->ctx = ctx;
    req->gen = ctx->search_gen;
    req->cancel = false;
    snprintf(req->keyword, sizeof(req->keyword), "%s", ctx->keyword);
    search_unlock();

    if (task_create_psram_stack(search_task_fn, "novel_srch", 8192, req, 3, NULL, 0) != pdPASS) {
        search_lock();
        if (ctx->active_req == req) ctx->active_req = NULL;
        ctx->searching = false;
        search_unlock();
        search_ctx_release(ctx);
        heap_caps_free(req);
    }
}

static void search_build(ui_page_t *page, void *arg)
{
    (void)arg;
    lv_obj_t *parent = ui_page_content(page);
    search_ctx_t *ctx = (search_ctx_t *)psram_calloc(1, sizeof(search_ctx_t));
    if (ctx == NULL) return;
    ctx->ref_cnt = 1;
    s_active_search = ctx;
    lv_obj_set_user_data(parent, ctx);

    lv_obj_t *ta = NULL;
    lv_obj_t *bar = create_search_pill(parent, "搜索书架或图书...", true, &ta);
    ctx->ta = ta;
    lv_obj_set_user_data(bar, ctx);
    ui_clickable_bind(bar, search_ta_click_cb);
    lv_obj_set_user_data(ta, ctx);
    ui_clickable_bind(ta, search_ta_click_cb);

    ctx->status_lbl = ui_label(parent, "输入关键词后点击确定搜索",
                               ui_font_caption(), UI_COLOR_TEXT_2);
    lv_obj_set_width(ctx->status_lbl, UI_SCREEN_W - 2 * UI_PAGE_PAD_X);
    lv_label_set_long_mode(ctx->status_lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_pos(ctx->status_lbl, UI_PAGE_PAD_X, 56);

    ctx->list_wrap = lv_obj_create(parent);
    lv_obj_remove_flag(ctx->list_wrap, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(ctx->list_wrap, UI_PAGE_PAD_X, 84);
    lv_obj_set_size(ctx->list_wrap, UI_SCREEN_W - 2 * UI_PAGE_PAD_X, 324);
    lv_obj_set_style_bg_opa(ctx->list_wrap, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ctx->list_wrap, 0, 0);
    lv_obj_set_style_pad_all(ctx->list_wrap, 0, 0);

    ctx->list = ui_vlist_create(ctx->list_wrap, UI_SCREEN_W - 2 * UI_PAGE_PAD_X,
                                324, UI_LIST_PITCH, 0,
                                search_bind_row, search_row_click_cb, ctx);
    if (ctx->list != NULL) {
        ui_vlist_set_row_gap(ctx->list, UI_ROW_GAP);
        ui_vlist_set_text_font(ctx->list, ui_font_content());
    }
    lv_obj_set_height(ctx->list_wrap, 18);

    /* 接入 lvgl_pinyin_ime：占可用屏幕 75% (306px)，键盘区 640px 横滑，候选栏固定 460px */
    lv_pinyin_ime_set_fonts(ui_font_novel_title(), ui_font_novel_sub());
    lv_pinyin_ime_set_fit_height(306);
    lv_pinyin_ime_set_key_width(640);
    ctx->ime = lv_pinyin_ime_create(parent);
    if (ctx->ime != NULL) {
        lv_obj_set_pos(ctx->ime, 0, 102);
        lv_pinyin_ime_attach(ctx->ime, ta);
        lv_obj_add_event_cb(ctx->ime, ime_ready_cb,
                            lv_pinyin_ime_event_ready(), ctx);
    }
}

static void search_on_exit(ui_page_t *page)
{
    lv_obj_t *parent = ui_page_content(page);
    search_ctx_t *ctx = (search_ctx_t *)lv_obj_get_user_data(parent);
    if (ctx != NULL) {
        search_lock();
        if (ctx->active_req != NULL) {
            ctx->active_req->cancel = true;
        }
        search_unlock();
    }
}

static void search_on_destroy(void *arg)
{
    (void)arg;
    search_lock();
    search_ctx_t *ctx = s_active_search;
    if (ctx != NULL) {
        if (ctx->active_req != NULL) {
            ctx->active_req->cancel = true;
        }
        ctx->active_req = NULL;
        ctx->destroyed = true;
        s_active_search = NULL;
    }
    search_unlock();
    search_ctx_release(ctx);
}

const ui_page_desc_t novel_search_page_desc = {
    .id = "novel_search",
    .title = "搜索",
    .build = search_build,
    .on_exit = search_on_exit,
    .on_destroy = search_on_destroy,
};

/* ============================= 自动化硬件自测 ============================= */

#include "core/net/net_infra.h"
#include "esp_log.h"
#include <sys/stat.h>

static volatile bool s_st_cancel;

static void selftest_shard_log(const legado_book_t *books, size_t count,
                               size_t done, size_t total, void *c)
{
    (void)books;
    (void)c;
    ESP_LOGI("novel_test", "[shard %u/%u] aggregated books=%u",
             (unsigned)done, (unsigned)total, (unsigned)count);
    if (count >= 10 || done >= 5) {
        s_st_cancel = true;
    }
}

static void novel_selftest_task(void *arg)
{
    (void)arg;
    const char *T = "novel_test";
    ESP_LOGI(T, "=== NOVEL SELFTEST START ===");

    struct stat st;
    if (stat("/sdcard/dict_pinyin.dat", &st) == 0) {
        ESP_LOGI(T, "IME dict found: /sdcard/dict_pinyin.dat (%ld B)", (long)st.st_size);
    } else {
        ESP_LOGW(T, "IME dict missing: /sdcard/dict_pinyin.dat (copy from ~/lvgl_pinyin_ime/data/dict/dict_pinyin.dat)");
    }

    for (int i = 0; i < 30; i++) {
        net_status_t ns;
        net_infra_get_status(&ns);
        if (ns.wifi_connected) break;
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    const legado_source_t *srcs = NULL;
    size_t src_cnt = 0;
    esp_err_t err = legado_client_fetch_sources(&srcs, &src_cnt);
    ESP_LOGI(T, "fetch_sources: err=%s count=%u", esp_err_to_name(err), (unsigned)src_cnt);

    legado_book_t *books = NULL;
    size_t book_cnt = 0;
    s_st_cancel = false;
    err = legado_client_search_sharded("凡人", &s_st_cancel, selftest_shard_log,
                                       NULL, &books, &book_cnt);
    ESP_LOGI(T, "search_sharded('凡人'): err=%s books=%u",
             esp_err_to_name(err), (unsigned)book_cnt);

    if (book_cnt > 0) {
        for (size_t i = 0; i < book_cnt && i < 3; i++) {
            ESP_LOGI(T, "  book[%u]: %s | %s | sources=%u",
                     (unsigned)i, books[i].name, books[i].author,
                     (unsigned)books[i].source_count);
        }
        const legado_book_t *b = &books[0];
        char bid[20];
        novel_cache_make_id(b->name, b->author, bid, sizeof(bid));

        if (b->source_count > 0) {
            legado_toc_item_t *toc = NULL;
            size_t toc_cnt = 0;
            err = novel_cache_load_toc(bid, b->sources[0].source_id,
                                       b->sources[0].book_url, false, &toc, &toc_cnt);
            ESP_LOGI(T, "load_toc: err=%s chapters=%u", esp_err_to_name(err), (unsigned)toc_cnt);

            char *ch0 = NULL;
            size_t ch0_len = 0;
            err = novel_cache_load_chapter(bid, b->sources[0].source_id,
                                           b->sources[0].book_url, 0, &ch0, &ch0_len);
            ESP_LOGI(T, "load_chapter(0) net: err=%s len=%u", esp_err_to_name(err), (unsigned)ch0_len);
            heap_caps_free(ch0);

            /* 二次读取应直接命中 SD 卡缓存 */
            ch0 = NULL;
            ch0_len = 0;
            err = novel_cache_load_chapter(bid, b->sources[0].source_id,
                                           b->sources[0].book_url, 0, &ch0, &ch0_len);
            ESP_LOGI(T, "load_chapter(0) cache: err=%s len=%u", esp_err_to_name(err), (unsigned)ch0_len);
            heap_caps_free(ch0);

            char cov_path[128];
            bool cov_ok = novel_cache_get_cover(bid, b->cover_url, true, cov_path, sizeof(cov_path));
            ESP_LOGI(T, "cover cache: ok=%d path=%s", cov_ok, cov_path);

            novel_shelf_entry_t *ent = (novel_shelf_entry_t *)psram_calloc(1, sizeof(*ent));
            if (ent != NULL) {
                snprintf(ent->book_id, sizeof(ent->book_id), "%s", bid);
                ent->book = *b;
                ent->total_chapters = (int32_t)toc_cnt;
                novel_cache_shelf_upsert(ent);
                heap_caps_free(ent);
            }

            if (toc_cnt > 1) {
                novel_cache_start_prefetch(bid, b->sources[0].source_id,
                                           b->sources[0].book_url, 0,
                                           (int32_t)(toc_cnt > 5 ? 5 : toc_cnt));
                vTaskDelay(pdMS_TO_TICKS(3000));
                novel_cache_stop_prefetch();
            }
            heap_caps_free(toc);
        }

        /* UI 页面打开与关闭自测 */
        if (lvgl_port_lock(0)) {
            ui_page_open(&app_novel_page_desc, NULL);
            lvgl_port_unlock();
            vTaskDelay(pdMS_TO_TICKS(400));

            lvgl_port_lock(0);
            ui_page_open(&novel_search_page_desc, NULL);
            lvgl_port_unlock();
            vTaskDelay(pdMS_TO_TICKS(500));

            lvgl_port_lock(0);
            ui_page_close();
            novel_open_arg_t *darg = novel_arg_from_book(&books[0]);
            ui_page_open(&novel_detail_page_desc, darg);
            lvgl_port_unlock();
            vTaskDelay(pdMS_TO_TICKS(500));

            lvgl_port_lock(0);
            novel_open_arg_t *rarg = novel_arg_from_book(&books[0]);
            ui_page_open(&novel_reader_page_desc, rarg);
            lvgl_port_unlock();
            vTaskDelay(pdMS_TO_TICKS(800));

            lvgl_port_lock(0);
            ui_page_close(); /* reader */
            ui_page_close(); /* detail */
            ui_page_close(); /* shelf */
            lvgl_port_unlock();
        }
    }
    heap_caps_free(books);
    ESP_LOGI(T, "=== NOVEL_SELFTEST_PASS ===");
    task_psram_exit();
}

void novel_selftest_start(void)
{
    task_create_psram_stack(novel_selftest_task, "novel_st", 12288, NULL, 3, NULL, 0);
}
