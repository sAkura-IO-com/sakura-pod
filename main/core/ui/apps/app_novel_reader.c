/**
 * @file app_novel_reader.c
 * @brief 小说详情页、换源弹窗、目录浮层、阅读页与底部控制浮层
 */
#include "core/ui/apps/app_novel_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/api/pod_config.h"
#include "core/net/net_infra.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_gesture.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_toast.h"
#include "core/ui/ui_vlist.h"
#include "core/ui/ui_widget.h"
#include "core/utils/task_psram.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static void *psram_calloc(size_t n, size_t sz)
{
    void *p = heap_caps_calloc(n, sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : calloc(n, sz);
}

/* ============================ 共享换源/目录浮层 ============================ */

typedef void (*source_picked_cb_t)(size_t new_idx, void *ctx);
typedef void (*toc_picked_cb_t)(int32_t chapter_idx, void *ctx);

typedef struct {
    lv_obj_t *modal;
    legado_book_source_ref_t sources[LEGADO_MAX_SOURCES_PER_BOOK];
    size_t source_count;
    size_t cur_source;
    source_picked_cb_t on_pick;
    void *cb_ctx;
} src_modal_ctx_t;

static void src_modal_delete_cb(lv_event_t *e)
{
    lv_obj_t *m = (lv_obj_t *)lv_event_get_target(e);
    src_modal_ctx_t *mc = (src_modal_ctx_t *)lv_obj_get_user_data(m);
    if (mc != NULL) {
        heap_caps_free(mc);
        lv_obj_set_user_data(m, NULL);
    }
}

static void modal_close_cb(lv_event_t *e)
{
    lv_obj_t *btn = (lv_obj_t *)lv_event_get_current_target(e);
    lv_obj_t *modal = (lv_obj_t *)lv_obj_get_user_data(btn);
    if (modal != NULL) {
        lv_obj_delete_async(modal);
    }
}

static lv_obj_t *novel_modal_create(lv_obj_t *parent, const char *title)
{
    lv_obj_t *modal = lv_obj_create(parent);
    if (modal == NULL) return NULL;
    lv_obj_remove_flag(modal, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(modal, UI_SCREEN_W, 408);
    lv_obj_set_pos(modal, 0, 0);
    lv_obj_set_style_bg_color(modal, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(modal, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(modal, 0, 0);
    lv_obj_set_style_radius(modal, 0, 0);
    lv_obj_set_style_pad_all(modal, 0, 0);

    lv_obj_t *hdr = ui_label(modal, title, ui_font_title(), UI_COLOR_TEXT);
    lv_obj_set_width(hdr, UI_SCREEN_W - 2 * UI_PAGE_PAD_X - 56);
    lv_label_set_long_mode(hdr, LV_LABEL_LONG_CLIP);
    lv_obj_set_pos(hdr, UI_PAGE_PAD_X, 8);

    lv_obj_t *close_btn = lv_obj_create(modal);
    lv_obj_remove_flag(close_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(close_btn, 48, 48);
    lv_obj_set_pos(close_btn, UI_SCREEN_W - UI_PAGE_PAD_X - 48, 2);
    lv_obj_set_style_bg_opa(close_btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(close_btn, 0, 0);
    lv_obj_set_style_pad_all(close_btn, 0, 0);
    lv_obj_t *cico = ui_label(close_btn, LV_SYMBOL_CLOSE, &lv_font_montserrat_24,
                              UI_COLOR_TEXT_2);
    lv_obj_center(cico);
    lv_obj_set_user_data(close_btn, modal);
    ui_clickable_bind(close_btn, modal_close_cb);
    lv_obj_add_flag(modal, LV_OBJ_FLAG_EVENT_BUBBLE);
    return modal;
}

static lv_obj_t *novel_modal_list_host(lv_obj_t *modal)
{
    lv_obj_t *host = lv_obj_create(modal);
    lv_obj_remove_flag(host, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(host, UI_PAGE_PAD_X, 56);
    lv_obj_set_size(host, UI_SCREEN_W - 2 * UI_PAGE_PAD_X, 352);
    lv_obj_set_style_bg_opa(host, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(host, 0, 0);
    lv_obj_set_style_radius(host, 0, 0);
    lv_obj_set_style_pad_all(host, 0, 0);
    return host;
}

static void src_bind_row(lv_obj_t *row, uint32_t idx, void *c)
{
    src_modal_ctx_t *mc = (src_modal_ctx_t *)c;
    if (mc == NULL || idx >= mc->source_count) return;
    const legado_book_source_ref_t *s = &mc->sources[idx];
    const char *title = s->source_name[0] ? s->source_name : s->source_id;
    const char *sub = s->last_chapter[0] ? s->last_chapter : "可用";
    ui_vlist_set_text2(row, title, sub, NULL);
    ui_vlist_row_set_highlight(row, idx == mc->cur_source);
}

static void src_row_click(uint32_t idx, void *c)
{
    src_modal_ctx_t *mc = (src_modal_ctx_t *)c;
    if (mc == NULL || idx >= mc->source_count) return;
    source_picked_cb_t cb = mc->on_pick;
    void *ctx = mc->cb_ctx;
    lv_obj_t *m = mc->modal;
    lv_obj_delete_async(m);
    if (cb) cb(idx, ctx);
}

static void open_source_picker(lv_obj_t *parent, const novel_open_arg_t *arg,
                               source_picked_cb_t cb, void *cb_ctx)
{
    if (arg == NULL || arg->book.source_count == 0) {
        ui_toast_show("暂无可用书源");
        return;
    }
    src_modal_ctx_t *mc = (src_modal_ctx_t *)psram_calloc(1, sizeof(*mc));
    if (mc == NULL) return;

    lv_obj_t *modal = novel_modal_create(parent, "选择书源");
    if (modal == NULL) {
        heap_caps_free(mc);
        return;
    }
    mc->modal = modal;
    mc->source_count = arg->book.source_count;
    if (mc->source_count > LEGADO_MAX_SOURCES_PER_BOOK) {
        mc->source_count = LEGADO_MAX_SOURCES_PER_BOOK;
    }
    memcpy(mc->sources, arg->book.sources,
           mc->source_count * sizeof(legado_book_source_ref_t));
    mc->cur_source = arg->cur_source;
    mc->on_pick = cb;
    mc->cb_ctx = cb_ctx;
    lv_obj_set_user_data(modal, mc);
    lv_obj_add_event_cb(modal, src_modal_delete_cb, LV_EVENT_DELETE, NULL);

    lv_obj_t *host = novel_modal_list_host(modal);
    ui_vlist_t *vl = ui_vlist_create(host, UI_SCREEN_W - 2 * UI_PAGE_PAD_X,
                                     352, UI_LIST_PITCH,
                                     (uint32_t)mc->source_count, src_bind_row,
                                     src_row_click, mc);
    if (vl != NULL) {
        ui_vlist_set_row_gap(vl, UI_ROW_GAP);
        ui_vlist_set_text_font(vl, ui_font_content());
        ui_vlist_refresh(vl);
        if (mc->cur_source > 0 && mc->cur_source < mc->source_count) {
            ui_vlist_scroll_to(vl, (uint32_t)mc->cur_source, false);
        }
    }
}

typedef struct {
    int ref_cnt;
    size_t count;
    legado_toc_item_t *items;
} toc_buf_t;

static SemaphoreHandle_t s_toc_lock;
static portMUX_TYPE s_toc_lock_mux = portMUX_INITIALIZER_UNLOCKED;

static void toc_lock(void)
{
    if (s_toc_lock == NULL) {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_toc_lock_mux);
        if (s_toc_lock == NULL) {
            s_toc_lock = m;
            m = NULL;
        }
        portEXIT_CRITICAL(&s_toc_lock_mux);
        if (m != NULL) vSemaphoreDelete(m);
    }
    if (s_toc_lock != NULL) {
        xSemaphoreTake(s_toc_lock, portMAX_DELAY);
    }
}

static void toc_unlock(void)
{
    if (s_toc_lock != NULL) {
        xSemaphoreGive(s_toc_lock);
    }
}

static toc_buf_t *toc_buf_wrap(legado_toc_item_t *items, size_t count)
{
    if (items == NULL) return NULL;
    toc_buf_t *tb = (toc_buf_t *)psram_calloc(1, sizeof(toc_buf_t));
    if (tb == NULL) {
        heap_caps_free(items);
        return NULL;
    }
    tb->ref_cnt = 1;
    tb->count = count;
    tb->items = items;
    return tb;
}

static toc_buf_t *toc_buf_retain(toc_buf_t *tb)
{
    if (tb == NULL) return NULL;
    toc_lock();
    tb->ref_cnt++;
    toc_unlock();
    return tb;
}

static void toc_buf_release(toc_buf_t *tb)
{
    if (tb == NULL) return;
    toc_lock();
    int rc = --tb->ref_cnt;
    toc_unlock();
    if (rc <= 0) {
        heap_caps_free(tb->items);
        heap_caps_free(tb);
    }
}

typedef struct {
    lv_obj_t *modal;
    ui_vlist_t *vl;
    toc_buf_t *toc;
    uint8_t *cached_bits;
    bool scan_done;
    bool alive;
    int ref_cnt;
    char book_id[20];
    int32_t cur_ch;
    toc_picked_cb_t on_pick;
    void *cb_ctx;
} toc_modal_ctx_t;

static void toc_modal_ctx_release(toc_modal_ctx_t *tc)
{
    if (tc == NULL) return;
    toc_lock();
    int rc = --tc->ref_cnt;
    bool free_now = (!tc->alive && rc <= 0);
    toc_unlock();
    if (free_now) {
        toc_buf_release(tc->toc);
        heap_caps_free(tc->cached_bits);
        heap_caps_free(tc);
    }
}

static void toc_modal_delete_cb(lv_event_t *e)
{
    lv_obj_t *m = (lv_obj_t *)lv_event_get_target(e);
    toc_modal_ctx_t *tc = (toc_modal_ctx_t *)lv_obj_get_user_data(m);
    if (tc != NULL) {
        lv_obj_set_user_data(m, NULL);
        toc_lock();
        tc->alive = false;
        tc->modal = NULL;
        tc->vl = NULL;
        toc_unlock();
        toc_modal_ctx_release(tc);
    }
}

typedef struct {
    toc_modal_ctx_t *tc;
    uint8_t *bits;
} toc_scan_msg_t;

static void toc_scan_done_async(void *p)
{
    toc_scan_msg_t *m = (toc_scan_msg_t *)p;
    toc_modal_ctx_t *tc = m->tc;
    toc_lock();
    bool apply = (tc != NULL && tc->alive && tc->vl != NULL);
    toc_unlock();
    if (apply) {
        heap_caps_free(tc->cached_bits);
        tc->cached_bits = m->bits;
        tc->scan_done = true;
        ui_vlist_refresh(tc->vl);
    } else {
        heap_caps_free(m->bits);
    }
    toc_modal_ctx_release(tc);
    heap_caps_free(m);
}

static void toc_scan_task(void *p)
{
    toc_modal_ctx_t *tc = (toc_modal_ctx_t *)p;
    char book_id[20];
    size_t count = 0;

    toc_lock();
    bool ok = tc->alive && tc->toc != NULL;
    if (ok) {
        snprintf(book_id, sizeof(book_id), "%s", tc->book_id);
        count = tc->toc->count;
    }
    toc_unlock();

    if (!ok || count == 0) {
        toc_modal_ctx_release(tc);
        task_psram_exit();
        return;
    }

    size_t bit_bytes = (count + 7u) / 8u;
    uint8_t *bits = (uint8_t *)psram_calloc(1, bit_bytes);
    if (bits != NULL) {
        novel_cache_scan_cached_chapters(book_id, bits, count);
    }

    toc_scan_msg_t *msg = (toc_scan_msg_t *)psram_calloc(1, sizeof(*msg));
    if (msg != NULL) {
        msg->tc = tc;
        msg->bits = bits;
        if (lv_async_call(toc_scan_done_async, msg) == LV_RESULT_OK) {
            task_psram_exit();
            return;
        }
        heap_caps_free(msg);
    }
    heap_caps_free(bits);
    toc_modal_ctx_release(tc);
    task_psram_exit();
}

static void toc_bind_row(lv_obj_t *row, uint32_t idx, void *c)
{
    toc_modal_ctx_t *tc = (toc_modal_ctx_t *)c;
    if (tc == NULL || tc->toc == NULL || tc->toc->items == NULL ||
        idx >= tc->toc->count) {
        return;
    }
    const char *t = tc->toc->items[idx].title;
    char fallback[32];
    if (t == NULL || t[0] == '\0') {
        snprintf(fallback, sizeof(fallback), "第 %u 章", (unsigned)(idx + 1));
        t = fallback;
    }
    const char *sub = "未缓存";
    if (tc->cached_bits != NULL) {
        bool cached = ((tc->cached_bits[idx >> 3] >> (idx & 7u)) & 1u) != 0;
        sub = cached ? "已缓存" : "未缓存";
    } else if (!tc->scan_done) {
        sub = " ";
    }
    ui_vlist_set_text2(row, t, sub, NULL);
    ui_vlist_row_set_highlight(row, (int32_t)idx == tc->cur_ch);
}

static void toc_row_click(uint32_t idx, void *c)
{
    toc_modal_ctx_t *tc = (toc_modal_ctx_t *)c;
    if (tc == NULL || tc->toc == NULL || idx >= tc->toc->count) return;
    toc_picked_cb_t cb = tc->on_pick;
    void *ctx = tc->cb_ctx;
    lv_obj_t *m = tc->modal;
    lv_obj_delete_async(m);
    if (cb) cb((int32_t)idx, ctx);
}

static void open_toc_modal(lv_obj_t *parent, toc_buf_t *toc,
                           const char *book_id, int32_t cur_ch,
                           toc_picked_cb_t cb, void *cb_ctx)
{
    if (toc == NULL || toc->items == NULL || toc->count == 0) {
        ui_toast_show("目录尚未加载");
        return;
    }
    toc_modal_ctx_t *tc = (toc_modal_ctx_t *)psram_calloc(1, sizeof(*tc));
    if (tc == NULL) {
        ui_toast_show("内存不足，无法打开目录");
        return;
    }
    char hbuf[48];
    snprintf(hbuf, sizeof(hbuf), "目录（%u 章）", (unsigned)toc->count);
    lv_obj_t *modal = novel_modal_create(parent, hbuf);
    if (modal == NULL) {
        heap_caps_free(tc);
        return;
    }

    tc->modal = modal;
    tc->toc = toc_buf_retain(toc);
    tc->alive = true;
    tc->ref_cnt = 1;
    if (book_id != NULL) {
        snprintf(tc->book_id, sizeof(tc->book_id), "%s", book_id);
    }
    tc->cur_ch = cur_ch;
    tc->on_pick = cb;
    tc->cb_ctx = cb_ctx;
    lv_obj_set_user_data(modal, tc);
    lv_obj_add_event_cb(modal, toc_modal_delete_cb, LV_EVENT_DELETE, NULL);

    lv_obj_t *host = novel_modal_list_host(modal);
    ui_vlist_t *vl = ui_vlist_create(host, UI_SCREEN_W - 2 * UI_PAGE_PAD_X,
                                     352, UI_LIST_PITCH,
                                     (uint32_t)toc->count, toc_bind_row,
                                     toc_row_click, tc);
    tc->vl = vl;
    if (vl != NULL) {
        ui_vlist_set_row_gap(vl, UI_ROW_GAP);
        ui_vlist_set_text_font(vl, ui_font_content());
        ui_vlist_refresh(vl);
        if (cur_ch > 0 && (size_t)cur_ch < toc->count) {
            ui_vlist_scroll_to(vl, (uint32_t)cur_ch, false);
        }
    }

    toc_lock();
    tc->ref_cnt++;
    toc_unlock();
    if (task_create_psram_stack(toc_scan_task, "novel_tscan", 6144, tc, 3, NULL, 0) != pdPASS) {
        tc->scan_done = true;
        toc_modal_ctx_release(tc);
    }
}

/* =========================== Page 4: 书籍详情页 =========================== */

typedef struct {
    novel_open_arg_t *arg;
    lv_obj_t *parent;
    lv_obj_t *intro_lbl;
    lv_obj_t *shelf_btn_lbl;
    lv_obj_t *src_chip_lbl;
    toc_buf_t *toc;
    bool initial_load_done;
    volatile bool destroyed;
    int ref_cnt;
    uint32_t gen;
} detail_ctx_t;

static detail_ctx_t *s_detail_ctx;
static SemaphoreHandle_t s_detail_lock;
static portMUX_TYPE s_detail_lock_mux = portMUX_INITIALIZER_UNLOCKED;

static void detail_lock(void)
{
    if (s_detail_lock == NULL) {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_detail_lock_mux);
        if (s_detail_lock == NULL) {
            s_detail_lock = m;
            m = NULL;
        }
        portEXIT_CRITICAL(&s_detail_lock_mux);
        if (m != NULL) vSemaphoreDelete(m);
    }
    if (s_detail_lock != NULL) {
        xSemaphoreTake(s_detail_lock, portMAX_DELAY);
    }
}

static void detail_unlock(void)
{
    if (s_detail_lock != NULL) {
        xSemaphoreGive(s_detail_lock);
    }
}

static void detail_ctx_release(detail_ctx_t *ctx)
{
    if (ctx == NULL) return;
    detail_lock();
    int rc = --ctx->ref_cnt;
    bool free_now = (ctx->destroyed && rc <= 0);
    detail_unlock();
    if (free_now) {
        toc_buf_release(ctx->toc);
        heap_caps_free(ctx->arg);
        heap_caps_free(ctx);
    }
}

typedef struct {
    detail_ctx_t *ctx;
    uint32_t gen;
    char book_id[20];
    char source_id[48];
    char book_url[256];
    legado_book_t book;
    bool need_detail;
} detail_req_t;

typedef struct {
    detail_ctx_t *ctx;
    uint32_t gen;
    legado_book_t book;
    legado_toc_item_t *toc;
    size_t toc_cnt;
} detail_async_t;

static void detail_apply_async(void *p)
{
    detail_async_t *m = (detail_async_t *)p;
    detail_ctx_t *ctx = m->ctx;

    detail_lock();
    bool alive = (ctx != NULL && ctx == s_detail_ctx && !ctx->destroyed && m->gen == ctx->gen);
    detail_unlock();

    if (!alive) {
        heap_caps_free(m->toc);
        detail_ctx_release(ctx);
        heap_caps_free(m);
        return;
    }
    ctx->arg->book = m->book;
    if (m->toc != NULL) {
        toc_buf_release(ctx->toc);
        ctx->toc = toc_buf_wrap(m->toc, m->toc_cnt);
        ctx->arg->total_chapters = (int32_t)m->toc_cnt;
    }
    if (ctx->intro_lbl) {
        lv_label_set_text(ctx->intro_lbl,
                          ctx->arg->book.intro[0] ? ctx->arg->book.intro : "暂无简介");
    }
    detail_ctx_release(ctx);
    heap_caps_free(m);
}

static void detail_fetch_task(void *p)
{
    detail_req_t *req = (detail_req_t *)p;
    detail_ctx_t *ctx = req->ctx;
    detail_lock();
    bool destroyed = ctx->destroyed;
    detail_unlock();
    if (destroyed) {
        detail_ctx_release(ctx);
        heap_caps_free(req);
        task_psram_exit();
        return;
    }

    detail_async_t *m = (detail_async_t *)psram_calloc(1, sizeof(*m));
    if (m == NULL) {
        detail_ctx_release(ctx);
        heap_caps_free(req);
        task_psram_exit();
        return;
    }
    m->ctx = ctx;
    m->gen = req->gen;
    m->book = req->book;

    /* 优先读 SD 卡缓存目录，保证离线秒开已缓存书籍 */
    novel_cache_load_toc(req->book_id, req->source_id, req->book_url,
                         false, &m->toc, &m->toc_cnt);
    if (req->need_detail && req->source_id[0] != '\0' && req->book_url[0] != '\0') {
        net_status_t ns;
        net_infra_get_status(&ns);
        if (ns.wifi_connected) {
            legado_client_fetch_detail(req->source_id, req->book_url, &m->book);
        }
    }

    if (lv_async_call(detail_apply_async, m) != LV_RESULT_OK) {
        heap_caps_free(m->toc);
        heap_caps_free(m);
        detail_ctx_release(ctx);
    }
    heap_caps_free(req);
    task_psram_exit();
}

static void detail_start_fetch(detail_ctx_t *ctx)
{
    if (ctx == NULL || ctx->arg == NULL) return;
    detail_req_t *req = (detail_req_t *)psram_calloc(1, sizeof(*req));
    if (req == NULL) return;

    detail_lock();
    if (ctx->destroyed) {
        detail_unlock();
        heap_caps_free(req);
        return;
    }
    ctx->gen++;
    ctx->ref_cnt++;
    req->ctx = ctx;
    req->gen = ctx->gen;
    snprintf(req->book_id, sizeof(req->book_id), "%s", ctx->arg->book_id);
    req->book = ctx->arg->book;
    req->need_detail = (ctx->arg->book.intro[0] == '\0');
    if (ctx->arg->book.source_count > 0) {
        size_t si = ctx->arg->cur_source < ctx->arg->book.source_count
                        ? ctx->arg->cur_source : 0;
        const legado_book_source_ref_t *ref = &ctx->arg->book.sources[si];
        snprintf(req->source_id, sizeof(req->source_id), "%s", ref->source_id);
        snprintf(req->book_url, sizeof(req->book_url), "%s", ref->book_url);
    }
    detail_unlock();

    if (task_create_psram_stack(detail_fetch_task, "novel_dtl", 8192, req, 3, NULL, 0) != pdPASS) {
        detail_ctx_release(ctx);
        heap_caps_free(req);
    }
}

static void detail_shelf_btn_cb(lv_event_t *e)
{
    (void)e;
    detail_ctx_t *ctx = s_detail_ctx;
    if (ctx == NULL || ctx->arg == NULL) return;
    if (ctx->arg->in_shelf) {
        novel_cache_shelf_remove(ctx->arg->book_id);
        ctx->arg->in_shelf = false;
        lv_label_set_text(ctx->shelf_btn_lbl, "加入书架");
        ui_toast_show("已移出书架");
    } else {
        novel_shelf_entry_t *ent = (novel_shelf_entry_t *)psram_calloc(1, sizeof(*ent));
        if (ent != NULL) {
            snprintf(ent->book_id, sizeof(ent->book_id), "%s", ctx->arg->book_id);
            ent->book = ctx->arg->book;
            ent->cur_source = ctx->arg->cur_source;
            ent->cur_chapter = ctx->arg->cur_chapter;
            ent->total_chapters = ctx->arg->total_chapters;
            ent->scroll_y = ctx->arg->scroll_y;
            novel_cache_shelf_upsert(ent);
            ctx->arg->in_shelf = true;
            lv_label_set_text(ctx->shelf_btn_lbl, "已在书架");
            ui_toast_show("已加入书架并后台缓存");
            if (ent->book.source_count > 0 && ent->total_chapters > 0) {
                size_t si = ent->cur_source < ent->book.source_count
                                ? ent->cur_source : 0;
                const legado_book_source_ref_t *ref = &ent->book.sources[si];
                novel_cache_start_prefetch(ent->book_id, ref->source_id,
                                           ref->book_url, ent->cur_chapter,
                                           ent->total_chapters);
            }
            heap_caps_free(ent);
        }
    }
}

static void detail_toc_picked(int32_t chapter_idx, void *c)
{
    detail_ctx_t *ctx = (detail_ctx_t *)c;
    if (ctx == NULL || ctx->arg == NULL) return;
    ctx->arg->cur_chapter = chapter_idx;
    ctx->arg->scroll_y = 0;
    novel_open_arg_t *rarg = novel_arg_clone(ctx->arg);
    if (rarg) ui_page_open(&novel_reader_page_desc, rarg);
}

static void detail_toc_btn_cb(lv_event_t *e)
{
    (void)e;
    detail_ctx_t *ctx = s_detail_ctx;
    if (ctx == NULL || ctx->arg == NULL) return;
    open_toc_modal(ctx->parent, ctx->toc, ctx->arg->book_id,
                   ctx->arg->cur_chapter, detail_toc_picked, ctx);
}

static void detail_src_picked(size_t new_idx, void *c)
{
    detail_ctx_t *ctx = (detail_ctx_t *)c;
    if (ctx == NULL || ctx->arg == NULL) return;
    net_status_t ns;
    net_infra_get_status(&ns);
    if (!ns.wifi_connected) {
        ui_toast_show("无网络连接，无法换源");
        return;
    }
    ctx->arg->cur_source = new_idx;
    if (ctx->arg->in_shelf) {
        novel_cache_switch_source(ctx->arg->book_id, new_idx);
    }
    if (ctx->src_chip_lbl) {
        char buf[32];
        snprintf(buf, sizeof(buf), "换源(%u)",
                 (unsigned)ctx->arg->book.source_count);
        lv_label_set_text(ctx->src_chip_lbl, buf);
    }
    ui_toast_show("已切换书源");
    detail_start_fetch(ctx);
}

static void detail_src_btn_cb(lv_event_t *e)
{
    (void)e;
    detail_ctx_t *ctx = s_detail_ctx;
    if (ctx == NULL) return;
    open_source_picker(ctx->parent, ctx->arg, detail_src_picked, ctx);
}

static void detail_read_btn_cb(lv_event_t *e)
{
    (void)e;
    detail_ctx_t *ctx = s_detail_ctx;
    if (ctx == NULL || ctx->arg == NULL) return;
    novel_open_arg_t *rarg = novel_arg_clone(ctx->arg);
    if (rarg) ui_page_open(&novel_reader_page_desc, rarg);
}

static void detail_screen_loaded_cb(lv_event_t *e)
{
    detail_ctx_t *ctx = (detail_ctx_t *)lv_event_get_user_data(e);
    if (ctx == NULL || ctx != s_detail_ctx || ctx->destroyed || ctx->arg == NULL) return;
    if (!ctx->initial_load_done) {
        ctx->initial_load_done = true;
        return;
    }
    novel_shelf_entry_t *ent = (novel_shelf_entry_t *)psram_calloc(1, sizeof(*ent));
    if (ent != NULL) {
        if (novel_cache_shelf_find(ctx->arg->book_id, ent)) {
            bool source_changed = (ent->cur_source != ctx->arg->cur_source);
            ctx->arg->in_shelf = true;
            ctx->arg->cur_source = ent->cur_source;
            ctx->arg->cur_chapter = ent->cur_chapter;
            if (ent->total_chapters > 0) {
                ctx->arg->total_chapters = ent->total_chapters;
            }
            ctx->arg->scroll_y = ent->scroll_y;
            if (ctx->shelf_btn_lbl) {
                lv_label_set_text(ctx->shelf_btn_lbl, "已在书架");
            }
            if (source_changed) {
                toc_buf_release(ctx->toc);
                ctx->toc = NULL;
                detail_start_fetch(ctx);
            }
        }
        heap_caps_free(ent);
    }
}

static void detail_build(ui_page_t *page, void *arg_ptr)
{
    lv_obj_t *parent = ui_page_content(page);
    novel_open_arg_t *arg = (novel_open_arg_t *)arg_ptr;
    if (arg == NULL) return;
    detail_ctx_t *ctx = (detail_ctx_t *)psram_calloc(1, sizeof(detail_ctx_t));
    if (ctx == NULL) return;
    ctx->arg = arg;
    ctx->parent = parent;
    ctx->ref_cnt = 1;
    s_detail_ctx = ctx;
    lv_obj_add_event_cb(ui_page_screen(page), detail_screen_loaded_cb,
                        LV_EVENT_SCREEN_LOADED, ctx);

    /* 对齐 Figma 38:203: 上部封面 73x98 @ (21, 15) */
    lv_obj_t *cov = lv_obj_create(parent);
    lv_obj_remove_flag(cov, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(cov, 73, 98);
    lv_obj_set_pos(cov, 21, 15);
    lv_obj_set_style_bg_color(cov, lv_color_hex(0x141414), 0);
    lv_obj_set_style_bg_opa(cov, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(cov, 1, 0);
    lv_obj_set_style_border_color(cov, lv_color_hex(0x2B2B2B), 0);
    lv_obj_set_style_radius(cov, 5, 0);
    lv_obj_set_style_pad_all(cov, 0, 0);
    lv_obj_set_style_clip_corner(cov, true, 0);

    lv_obj_t *img = lv_image_create(cov);
    lv_obj_set_size(img, 73, 98);
    lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN);
    novel_async_load_cover(img, arg->book_id, arg->book.cover_url, true);

    lv_obj_t *title = ui_label(parent, arg->book.name, ui_font_novel_title(), 0xFFFFFF);
    lv_obj_set_width(title, 315);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(title, 120, 15);

    lv_obj_t *author = ui_label(parent, arg->book.author[0] ? arg->book.author : "未知作者",
                                ui_font_novel_sub(), 0x65656A);
    lv_obj_set_width(author, 315);
    lv_obj_set_pos(author, 120, 44);

    /* 换源标签按钮 */
    lv_obj_t *src_chip = lv_obj_create(parent);
    lv_obj_remove_flag(src_chip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(src_chip, LV_SIZE_CONTENT, 26);
    lv_obj_set_pos(src_chip, 120, 74);
    lv_obj_set_style_bg_color(src_chip, lv_color_hex(0x2B2B2B), 0);
    lv_obj_set_style_bg_opa(src_chip, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(src_chip, 0, 0);
    lv_obj_set_style_radius(src_chip, 4, 0);
    lv_obj_set_style_pad_hor(src_chip, 8, 0);
    lv_obj_set_style_pad_ver(src_chip, 0, 0);
    char sbuf[32];
    snprintf(sbuf, sizeof(sbuf), "换源(%u)", (unsigned)arg->book.source_count);
    ctx->src_chip_lbl = ui_label(src_chip, sbuf, ui_font_novel_tag(), 0xA0A0A0);
    lv_obj_center(ctx->src_chip_lbl);
    ui_clickable_bind(src_chip, detail_src_btn_cb);

    /* 中部可滚动简介 (21, 128, 419x186) */
    lv_obj_t *intro_box = lv_obj_create(parent);
    lv_obj_set_size(intro_box, 419, 186);
    lv_obj_set_pos(intro_box, 21, 128);
    lv_obj_set_scroll_dir(intro_box, LV_DIR_VER);
    lv_obj_set_style_bg_opa(intro_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(intro_box, 0, 0);
    lv_obj_set_style_pad_all(intro_box, 0, 0);

    ctx->intro_lbl = ui_label_wrap(intro_box,
                                   arg->book.intro[0] ? arg->book.intro : "正在加载简介...",
                                   ui_font_novel_title(), 0xFFFFFF, 415);
    lv_obj_set_style_text_line_space(ctx->intro_lbl, 6, 0);

    /* 底部三按钮 y=337 (389-52), h=48, r=100 */
    lv_obj_t *b1 = lv_obj_create(parent);
    lv_obj_remove_flag(b1, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(b1, 105, 48);
    lv_obj_set_pos(b1, 21, 337);
    lv_obj_set_style_bg_color(b1, lv_color_hex(0x2B2B2B), 0);
    lv_obj_set_style_bg_opa(b1, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(b1, 0, 0);
    lv_obj_set_style_radius(b1, 100, 0);
    ctx->shelf_btn_lbl = ui_label(b1, arg->in_shelf ? "已在书架" : "加入书架",
                                  ui_font_novel_sub(), 0xFFFFFF);
    lv_obj_center(ctx->shelf_btn_lbl);
    ui_clickable_bind(b1, detail_shelf_btn_cb);

    lv_obj_t *b2 = lv_obj_create(parent);
    lv_obj_remove_flag(b2, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(b2, 105, 48);
    lv_obj_set_pos(b2, 135, 337);
    lv_obj_set_style_bg_color(b2, lv_color_hex(0x2B2B2B), 0);
    lv_obj_set_style_bg_opa(b2, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(b2, 0, 0);
    lv_obj_set_style_radius(b2, 100, 0);
    lv_obj_t *b2l = ui_label(b2, "目录", ui_font_novel_sub(), 0xFFFFFF);
    lv_obj_center(b2l);
    ui_clickable_bind(b2, detail_toc_btn_cb);

    lv_obj_t *b3 = lv_obj_create(parent);
    lv_obj_remove_flag(b3, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(b3, 192, 48);
    lv_obj_set_pos(b3, 248, 337);
    lv_obj_set_style_bg_color(b3, lv_color_hex(0x0088FF), 0);
    lv_obj_set_style_bg_opa(b3, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(b3, 0, 0);
    lv_obj_set_style_radius(b3, 100, 0);
    lv_obj_t *b3l = ui_label(b3, "立即阅读", ui_font_novel_sub(), 0xFFFFFF);
    lv_obj_center(b3l);
    ui_clickable_bind(b3, detail_read_btn_cb);

    detail_start_fetch(ctx);
}

static void detail_on_destroy(void *arg_ptr)
{
    detail_lock();
    detail_ctx_t *ctx = s_detail_ctx;
    if (ctx != NULL) {
        ctx->destroyed = true;
        s_detail_ctx = NULL;
    }
    detail_unlock();
    if (ctx != NULL) {
        detail_ctx_release(ctx);
    } else {
        heap_caps_free(arg_ptr);
    }
}

const ui_page_desc_t novel_detail_page_desc = {
    .id = "novel_detail",
    .title = "书籍详情",
    .build = detail_build,
    .on_destroy = detail_on_destroy,
};

/* ======================= Page 5 & 6: 阅读页 + 浮层 ======================= */

#define READER_WF_MAX_CH 3

typedef struct {
    novel_open_arg_t *arg;
    lv_obj_t *parent;
    lv_obj_t *ch_lbl;
    lv_obj_t *scroll_box;
    lv_obj_t *body_lbl;
    lv_obj_t *wf_labels[READER_WF_MAX_CH];
    size_t wf_count;
    lv_obj_t *overlay;
    lv_obj_t *slider;
    lv_obj_t *mode_lbl;
    int32_t read_mode; /* 0=左右点击翻页, 1=瀑布流下滑 */
    int32_t wf_last_ch;
    bool wf_loading;
    int32_t prev_pre_idx;
    char *prev_pre_text;
    int32_t next_pre_idx;
    char *next_pre_text;
    toc_buf_t *toc;
    size_t toc_cnt;
    volatile bool destroyed;
    int ref_cnt;
    uint32_t load_gen;
} reader_ctx_t;

static reader_ctx_t *s_reader_ctx;
static SemaphoreHandle_t s_reader_lock;
static portMUX_TYPE s_reader_lock_mux = portMUX_INITIALIZER_UNLOCKED;

static void reader_lock(void)
{
    if (s_reader_lock == NULL) {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_reader_lock_mux);
        if (s_reader_lock == NULL) {
            s_reader_lock = m;
            m = NULL;
        }
        portEXIT_CRITICAL(&s_reader_lock_mux);
        if (m != NULL) vSemaphoreDelete(m);
    }
    if (s_reader_lock != NULL) {
        xSemaphoreTake(s_reader_lock, portMAX_DELAY);
    }
}

static void reader_unlock(void)
{
    if (s_reader_lock != NULL) {
        xSemaphoreGive(s_reader_lock);
    }
}

static void reader_ctx_release(reader_ctx_t *ctx)
{
    if (ctx == NULL) return;
    reader_lock();
    int rc = --ctx->ref_cnt;
    bool free_now = (ctx->destroyed && rc <= 0);
    reader_unlock();
    if (free_now) {
        heap_caps_free(ctx->prev_pre_text);
        heap_caps_free(ctx->next_pre_text);
        toc_buf_release(ctx->toc);
        heap_caps_free(ctx->arg);
        heap_caps_free(ctx);
    }
}

typedef struct {
    reader_ctx_t *ctx;
    uint32_t gen;
    char book_id[20];
    char source_id[48];
    char book_url[256];
    int32_t cur_chapter;
    int32_t target_scroll_y;
    size_t toc_cnt;
    bool need_toc;
    bool in_shelf;
    bool already_loaded;
} reader_req_t;

typedef struct {
    reader_ctx_t *ctx;
    uint32_t gen;
    int32_t ch_idx;
    int32_t target_scroll_y;
    char *text;
    int32_t prev_idx;
    char *prev_text;
    int32_t next_idx;
    char *next_text;
    legado_toc_item_t *toc;
    size_t toc_cnt;
    bool append_mode;
    bool already_loaded;
} reader_async_t;

static void reader_scroll_apply(lv_obj_t *scroll_box, int32_t target_y, int32_t *out_y)
{
    lv_obj_scroll_to_y(scroll_box, 0, LV_ANIM_OFF);
    lv_obj_update_layout(scroll_box);
    if (target_y < 0) {
        int32_t bot = lv_obj_get_scroll_bottom(scroll_box);
        if (bot > 0) {
            lv_obj_scroll_to_y(scroll_box, bot, LV_ANIM_OFF);
        }
    } else if (target_y > 0) {
        lv_obj_scroll_to_y(scroll_box, target_y, LV_ANIM_OFF);
    }
    if (out_y != NULL) {
        *out_y = lv_obj_get_scroll_y(scroll_box);
    }
}

static void reader_apply_async(void *p)
{
    reader_async_t *m = (reader_async_t *)p;
    reader_ctx_t *ctx = m->ctx;

    reader_lock();
    bool alive = (ctx != NULL && ctx == s_reader_ctx && !ctx->destroyed &&
                  m->gen == ctx->load_gen);
    reader_unlock();

    if (!alive) {
        heap_caps_free(m->text);
        heap_caps_free(m->prev_text);
        heap_caps_free(m->next_text);
        heap_caps_free(m->toc);
        reader_ctx_release(ctx);
        heap_caps_free(m);
        return;
    }
    if (m->append_mode) {
        ctx->wf_loading = false;
        if (m->text != NULL) {
            const char *title = (ctx->toc && ctx->toc->items &&
                                 (size_t)m->ch_idx < ctx->toc_cnt)
                                    ? ctx->toc->items[m->ch_idx].title
                                    : "";
            size_t add_len = strlen(title) + strlen(m->text) + 32;
            char *hdr = (char *)psram_calloc(1, add_len);
            if (hdr != NULL) {
                snprintf(hdr, add_len, "—— %s ——\n\n%s", title, m->text);
                if (ctx->wf_count >= READER_WF_MAX_CH && ctx->wf_labels[0] != NULL) {
                    int32_t cur_y = lv_obj_get_scroll_y(ctx->scroll_box);
                    int32_t top_h = lv_obj_get_height(ctx->wf_labels[0]) + 16;
                    lv_obj_delete(ctx->wf_labels[0]);
                    for (size_t i = 1; i < ctx->wf_count; i++) {
                        ctx->wf_labels[i - 1] = ctx->wf_labels[i];
                    }
                    ctx->wf_count--;
                    ctx->body_lbl = ctx->wf_count > 0 ? ctx->wf_labels[0] : NULL;
                    lv_obj_update_layout(ctx->scroll_box);
                    int32_t ny = cur_y > top_h ? cur_y - top_h : 0;
                    lv_obj_scroll_to_y(ctx->scroll_box, ny, LV_ANIM_OFF);
                }
                lv_obj_t *lbl = ui_label_wrap(ctx->scroll_box, hdr,
                                              ui_font_novel_body(), 0xFFFFFF, 396);
                if (lbl != NULL) {
                    lv_obj_set_style_text_line_space(lbl, 10, 0);
                    ctx->wf_labels[ctx->wf_count++] = lbl;
                    if (ctx->body_lbl == NULL) ctx->body_lbl = lbl;
                }
                heap_caps_free(hdr);
            }
            ctx->wf_last_ch = m->ch_idx;
            ctx->arg->cur_chapter = m->ch_idx;
            if (title[0]) lv_label_set_text(ctx->ch_lbl, title);
            if (ctx->slider) lv_slider_set_value(ctx->slider, m->ch_idx, LV_ANIM_OFF);
        } else {
            net_status_t ns;
            net_infra_get_status(&ns);
            ui_toast_show(ns.wifi_connected ? "章节加载失败" : "下一章未缓存，请联网后阅读");
        }
        heap_caps_free(m->text);
        heap_caps_free(m->prev_text);
        heap_caps_free(m->next_text);
        reader_ctx_release(ctx);
        heap_caps_free(m);
        return;
    }

    if (m->toc != NULL) {
        toc_buf_release(ctx->toc);
        ctx->toc = toc_buf_wrap(m->toc, m->toc_cnt);
        ctx->toc_cnt = ctx->toc ? ctx->toc->count : 0;
        ctx->arg->total_chapters = (int32_t)ctx->toc_cnt;
        if (ctx->slider && ctx->toc_cnt > 1) {
            lv_slider_set_range(ctx->slider, 0, (int32_t)(ctx->toc_cnt - 1));
        }
    }
    ctx->arg->cur_chapter = m->ch_idx;
    if (ctx->toc && ctx->toc->items && (size_t)m->ch_idx < ctx->toc_cnt) {
        lv_label_set_text(ctx->ch_lbl, ctx->toc->items[m->ch_idx].title);
    }
    if (ctx->slider) {
        lv_slider_set_value(ctx->slider, m->ch_idx, LV_ANIM_OFF);
    }
    ctx->wf_last_ch = m->ch_idx;
    if (m->prev_text != NULL) {
        heap_caps_free(ctx->prev_pre_text);
        ctx->prev_pre_text = m->prev_text;
        ctx->prev_pre_idx = m->prev_idx;
    }
    if (m->next_text != NULL) {
        heap_caps_free(ctx->next_pre_text);
        ctx->next_pre_text = m->next_text;
        ctx->next_pre_idx = m->next_idx;
    }
    if (!m->already_loaded &&
        (m->text != NULL || strcmp(lv_label_get_text(ctx->body_lbl), "正在加载章节...") == 0)) {
        if (m->text != NULL) {
            lv_label_set_text(ctx->body_lbl, m->text);
            reader_scroll_apply(ctx->scroll_box, m->target_scroll_y, &ctx->arg->scroll_y);
        } else {
            net_status_t ns;
            net_infra_get_status(&ns);
            lv_label_set_text(ctx->body_lbl,
                              ns.wifi_connected ? "章节内容加载失败，请检查网络或换源"
                                                : "章节未缓存，请联网后阅读");
            reader_scroll_apply(ctx->scroll_box, 0, &ctx->arg->scroll_y);
        }
    }
    heap_caps_free(m->text);
    reader_ctx_release(ctx);
    heap_caps_free(m);
}

static void reader_load_task(void *p)
{
    reader_req_t *req = (reader_req_t *)p;
    reader_ctx_t *ctx = req->ctx;

    reader_lock();
    bool aborted = (ctx->destroyed || req->gen != ctx->load_gen);
    reader_unlock();
    if (aborted) {
        reader_ctx_release(ctx);
        heap_caps_free(req);
        task_psram_exit();
        return;
    }

    legado_toc_item_t *toc = NULL;
    size_t toc_cnt = req->toc_cnt;
    if (req->need_toc) {
        novel_cache_load_toc(req->book_id, req->source_id, req->book_url,
                             false, &toc, &toc_cnt);
    }

    int32_t idx = req->cur_chapter;
    if (toc_cnt > 0 && idx >= (int32_t)toc_cnt) {
        idx = (int32_t)toc_cnt - 1;
    }

    char *text = NULL;
    if (!req->already_loaded) {
        novel_cache_load_chapter(req->book_id, req->source_id, req->book_url,
                                 idx, &text, NULL);
    }

    /* 从 SD 缓存双向预加载上一章和下一章到内存，确保前后翻页秒切 */
    char *prev_text = NULL;
    int32_t prev_idx = idx - 1;
    if (prev_idx >= 0) {
        novel_cache_load_chapter_cached(req->book_id, prev_idx, &prev_text, NULL);
    }

    char *next_text = NULL;
    int32_t next_idx = idx + 1;
    if (toc_cnt == 0 || next_idx < (int32_t)toc_cnt) {
        novel_cache_load_chapter_cached(req->book_id, next_idx, &next_text, NULL);
    }

    reader_lock();
    bool still_valid = (!ctx->destroyed && req->gen == ctx->load_gen);
    if (still_valid) {
        ctx->ref_cnt++; /* 为 async msg 持有额外引用，task 自身引用保留到函数末尾 */
    }
    reader_unlock();

    if (still_valid) {
        reader_async_t *m = (reader_async_t *)psram_calloc(1, sizeof(*m));
        if (m != NULL) {
            m->ctx = ctx;
            m->gen = req->gen;
            m->ch_idx = idx;
            m->target_scroll_y = req->target_scroll_y;
            m->text = text;
            m->prev_idx = prev_idx;
            m->prev_text = prev_text;
            m->next_idx = next_idx;
            m->next_text = next_text;
            m->toc = toc;
            m->toc_cnt = toc_cnt;
            m->already_loaded = req->already_loaded;
            if (lv_async_call(reader_apply_async, m) == LV_RESULT_OK) {
                text = NULL;
                prev_text = NULL;
                next_text = NULL;
                toc = NULL;
            } else {
                heap_caps_free(m);
                reader_ctx_release(ctx);
            }
        } else {
            reader_ctx_release(ctx);
        }
    }
    heap_caps_free(text);
    heap_caps_free(prev_text);
    heap_caps_free(next_text);
    heap_caps_free(toc);

    reader_lock();
    bool persist_ok = (!ctx->destroyed && req->gen == ctx->load_gen);
    reader_unlock();
    if (persist_ok && req->in_shelf) {
        int32_t sy = (req->target_scroll_y > 0) ? req->target_scroll_y : 0;
        novel_cache_update_progress(req->book_id, idx, (int32_t)toc_cnt, sy);
    }
    if (persist_ok && toc_cnt > 0 &&
        req->source_id[0] != '\0' && req->book_url[0] != '\0') {
        novel_cache_start_prefetch(req->book_id, req->source_id,
                                   req->book_url, idx, (int32_t)toc_cnt);
    }

    reader_ctx_release(ctx);
    heap_caps_free(req);
    task_psram_exit();
}

static void reader_start_load(reader_ctx_t *ctx, bool already_loaded,
                              int32_t target_scroll_y)
{
    if (ctx == NULL || ctx->arg == NULL) return;
    reader_req_t *req = (reader_req_t *)psram_calloc(1, sizeof(*req));
    if (req == NULL) return;

    reader_lock();
    if (ctx->destroyed) {
        reader_unlock();
        heap_caps_free(req);
        return;
    }
    ctx->ref_cnt++;
    req->ctx = ctx;
    req->gen = ctx->load_gen;
    snprintf(req->book_id, sizeof(req->book_id), "%s", ctx->arg->book_id);
    req->cur_chapter = ctx->arg->cur_chapter;
    req->target_scroll_y = target_scroll_y;
    req->toc_cnt = ctx->toc_cnt;
    req->need_toc = (ctx->toc == NULL);
    req->in_shelf = ctx->arg->in_shelf;
    req->already_loaded = already_loaded;
    if (ctx->arg->book.source_count > 0) {
        size_t si = ctx->arg->cur_source < ctx->arg->book.source_count
                        ? ctx->arg->cur_source : 0;
        const legado_book_source_ref_t *ref = &ctx->arg->book.sources[si];
        snprintf(req->source_id, sizeof(req->source_id), "%s", ref->source_id);
        snprintf(req->book_url, sizeof(req->book_url), "%s", ref->book_url);
    }
    reader_unlock();

    if (task_create_psram_stack(reader_load_task, "novel_rd", 8192, req, 3, NULL, 0) != pdPASS) {
        reader_ctx_release(ctx);
        heap_caps_free(req);
    }
}

static void wf_append_task(void *p)
{
    reader_req_t *req = (reader_req_t *)p;
    reader_ctx_t *ctx = req->ctx;

    reader_lock();
    bool aborted = (ctx->destroyed || req->gen != ctx->load_gen);
    reader_unlock();
    if (aborted) {
        reader_ctx_release(ctx);
        heap_caps_free(req);
        task_psram_exit();
        return;
    }

    char *text = NULL;
    novel_cache_load_chapter(req->book_id, req->source_id, req->book_url,
                             req->cur_chapter, &text, NULL);

    reader_lock();
    bool still_valid = (!ctx->destroyed && req->gen == ctx->load_gen);
    if (still_valid && req->in_shelf && text != NULL) {
        novel_cache_update_progress(req->book_id, req->cur_chapter,
                                    (int32_t)req->toc_cnt, 0);
    }
    bool dispatched = false;
    if (still_valid) {
        reader_async_t *m = (reader_async_t *)psram_calloc(1, sizeof(*m));
        if (m != NULL) {
            ctx->ref_cnt++;
            m->ctx = ctx;
            m->gen = req->gen;
            m->ch_idx = req->cur_chapter;
            m->text = text;
            m->append_mode = true;
            if (lv_async_call(reader_apply_async, m) == LV_RESULT_OK) {
                text = NULL;
                dispatched = true;
            } else {
                heap_caps_free(m);
                reader_unlock();
                reader_ctx_release(ctx);
                reader_lock();
            }
        }
    }
    if (!dispatched) {
        ctx->wf_loading = false;
    }
    reader_unlock();

    heap_caps_free(text);
    reader_ctx_release(ctx);
    heap_caps_free(req);
    task_psram_exit();
}

static void reader_scroll_cb(lv_event_t *e)
{
    (void)e;
    reader_ctx_t *ctx = s_reader_ctx;
    if (ctx == NULL || ctx->read_mode != 1 || ctx->wf_loading) return;
    if (ctx->toc_cnt > 0 && ctx->wf_last_ch + 1 >= (int32_t)ctx->toc_cnt) return;
    if (lv_obj_get_scroll_bottom(ctx->scroll_box) < 160) {
        reader_req_t *req = (reader_req_t *)psram_calloc(1, sizeof(*req));
        if (req == NULL) return;
        reader_lock();
        if (ctx->destroyed) {
            reader_unlock();
            heap_caps_free(req);
            return;
        }
        ctx->wf_loading = true;
        ctx->ref_cnt++;
        req->ctx = ctx;
        req->gen = ctx->load_gen;
        req->cur_chapter = ctx->wf_last_ch + 1;
        req->toc_cnt = ctx->toc_cnt;
        req->in_shelf = ctx->arg->in_shelf;
        snprintf(req->book_id, sizeof(req->book_id), "%s", ctx->arg->book_id);
        if (ctx->arg->book.source_count > 0) {
            size_t si = ctx->arg->cur_source < ctx->arg->book.source_count
                            ? ctx->arg->cur_source : 0;
            const legado_book_source_ref_t *ref = &ctx->arg->book.sources[si];
            snprintf(req->source_id, sizeof(req->source_id), "%s", ref->source_id);
            snprintf(req->book_url, sizeof(req->book_url), "%s", ref->book_url);
        }
        reader_unlock();
        if (task_create_psram_stack(wf_append_task, "novel_wf", 8192, req, 3, NULL, 0) != pdPASS) {
            ctx->wf_loading = false;
            reader_ctx_release(ctx);
            heap_caps_free(req);
        }
    }
}

static bool reader_is_valid_body_text(const char *txt)
{
    if (txt == NULL || txt[0] == '\0') return false;
    if (strcmp(txt, "正在加载章节...") == 0 ||
        strcmp(txt, "章节未缓存，请联网后阅读") == 0 ||
        strcmp(txt, "章节内容加载失败，请检查网络或换源") == 0) {
        return false;
    }
    return true;
}

static char *psram_strdup(const char *s)
{
    if (s == NULL) return NULL;
    size_t len = strlen(s);
    char *copy = (char *)psram_calloc(1, len + 1);
    if (copy != NULL) memcpy(copy, s, len + 1);
    return copy;
}

static void reader_goto_chapter_pos(reader_ctx_t *ctx, int32_t idx,
                                    int32_t target_scroll_y)
{
    if (ctx == NULL || idx < 0) return;
    if (ctx->toc_cnt > 0 && idx >= (int32_t)ctx->toc_cnt) return;

    int32_t old_idx = ctx->arg->cur_chapter;
    /* 切章前清理瀑布流多章残余对象，保持 body_lbl 为唯一基准块 */
    for (size_t i = 1; i < ctx->wf_count; i++) {
        if (ctx->wf_labels[i] != NULL) {
            lv_obj_delete(ctx->wf_labels[i]);
            ctx->wf_labels[i] = NULL;
        }
    }
    if (ctx->wf_labels[0] != NULL) {
        ctx->body_lbl = ctx->wf_labels[0];
        ctx->wf_count = 1;
    }
    /* 在点击翻页模式下，顺手把刚刚离开的相邻章节保留到内存预加载槽 */
    if (ctx->read_mode == 0 && old_idx != idx) {
        const char *cur_txt = lv_label_get_text(ctx->body_lbl);
        if (reader_is_valid_body_text(cur_txt)) {
            if (old_idx == idx - 1) {
                heap_caps_free(ctx->prev_pre_text);
                ctx->prev_pre_text = psram_strdup(cur_txt);
                ctx->prev_pre_idx = old_idx;
            } else if (old_idx == idx + 1) {
                heap_caps_free(ctx->next_pre_text);
                ctx->next_pre_text = psram_strdup(cur_txt);
                ctx->next_pre_idx = old_idx;
            }
        }
    }

    ctx->arg->cur_chapter = idx;
    ctx->arg->scroll_y = (target_scroll_y > 0) ? target_scroll_y : 0;
    ctx->wf_last_ch = idx;
    ctx->wf_loading = false;
    ctx->load_gen++;

    char *hit_text = NULL;
    if (ctx->next_pre_text != NULL && ctx->next_pre_idx == idx) {
        hit_text = ctx->next_pre_text;
        ctx->next_pre_text = NULL;
        ctx->next_pre_idx = -1;
    } else if (ctx->prev_pre_text != NULL && ctx->prev_pre_idx == idx) {
        hit_text = ctx->prev_pre_text;
        ctx->prev_pre_text = NULL;
        ctx->prev_pre_idx = -1;
    }

    bool pre_hit = false;
    if (hit_text != NULL) {
        /* 命中内存预加载（前章或后章），0ms 无感瞬切 */
        if (ctx->toc && ctx->toc->items && (size_t)idx < ctx->toc_cnt) {
            lv_label_set_text(ctx->ch_lbl, ctx->toc->items[idx].title);
        }
        if (ctx->slider) lv_slider_set_value(ctx->slider, idx, LV_ANIM_OFF);
        lv_label_set_text(ctx->body_lbl, hit_text);
        reader_scroll_apply(ctx->scroll_box, target_scroll_y, &ctx->arg->scroll_y);
        heap_caps_free(hit_text);
        pre_hit = true;
    } else {
        lv_label_set_text(ctx->body_lbl, "正在加载章节...");
    }
    reader_start_load(ctx, pre_hit, pre_hit ? ctx->arg->scroll_y : target_scroll_y);
}

static void reader_goto_chapter(reader_ctx_t *ctx, int32_t idx)
{
    reader_goto_chapter_pos(ctx, idx, 0);
}

static void reader_toggle_overlay(reader_ctx_t *ctx)
{
    if (ctx == NULL || ctx->overlay == NULL) return;
    if (lv_obj_has_flag(ctx->overlay, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_clear_flag(ctx->overlay, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(ctx->overlay, LV_OBJ_FLAG_HIDDEN);
    }
}

static void reader_body_click_cb(lv_event_t *e)
{
    reader_ctx_t *ctx = s_reader_ctx;
    if (ctx == NULL) return;

    if (ctx->read_mode == 1) {
        /* 瀑布流模式：点击任意处呼出/收起浮层 */
        reader_toggle_overlay(ctx);
        return;
    }

    /* 左右点击翻页模式：左 1/3 上一页，右 1/3 下一页，中间 1/3 呼出浮层 */
    lv_indev_t *indev = lv_indev_active();
    lv_point_t pt = { .x = UI_SCREEN_W / 2, .y = UI_SCREEN_H / 2 };
    if (indev != NULL) {
        lv_indev_get_point(indev, &pt);
    }
    if (pt.x < UI_SCREEN_W / 3) {
        int32_t sy = lv_obj_get_scroll_y(ctx->scroll_box);
        if (sy <= 4) {
            if (ctx->arg->cur_chapter > 0) {
                reader_goto_chapter_pos(ctx, ctx->arg->cur_chapter - 1, -1);
            } else {
                ui_toast_show("已是第一章");
            }
        } else {
            int32_t step = sy < 340 ? sy : 340;
            lv_obj_scroll_by(ctx->scroll_box, 0, step, LV_ANIM_OFF);
            ctx->arg->scroll_y = lv_obj_get_scroll_y(ctx->scroll_box);
        }
    } else if (pt.x > (UI_SCREEN_W * 2) / 3) {
        int32_t bot = lv_obj_get_scroll_bottom(ctx->scroll_box);
        if (bot <= 4) {
            if (ctx->toc_cnt == 0 || ctx->arg->cur_chapter + 1 < (int32_t)ctx->toc_cnt) {
                reader_goto_chapter(ctx, ctx->arg->cur_chapter + 1);
            } else {
                ui_toast_show("已是最后一章");
            }
        } else {
            int32_t step = bot < 340 ? bot : 340;
            lv_obj_scroll_by(ctx->scroll_box, 0, -step, LV_ANIM_OFF);
            ctx->arg->scroll_y = lv_obj_get_scroll_y(ctx->scroll_box);
        }
    } else {
        reader_toggle_overlay(ctx);
    }
}

static void reader_apply_mode(reader_ctx_t *ctx)
{
    if (ctx == NULL || ctx->scroll_box == NULL) return;
    if (ctx->read_mode == 1) {
        lv_obj_set_scroll_dir(ctx->scroll_box, LV_DIR_VER);
        if (ctx->mode_lbl) lv_label_set_text(ctx->mode_lbl, "瀑布");
    } else {
        lv_obj_set_scroll_dir(ctx->scroll_box, LV_DIR_NONE);
        if (ctx->mode_lbl) lv_label_set_text(ctx->mode_lbl, "翻页");
    }
}

static void reader_mode_cb(lv_event_t *e)
{
    (void)e;
    reader_ctx_t *ctx = s_reader_ctx;
    if (ctx == NULL) return;
    ctx->read_mode = (ctx->read_mode == 0) ? 1 : 0;
    pod_config_set_int("novel_rmode", ctx->read_mode);
    reader_apply_mode(ctx);
    ui_toast_show(ctx->read_mode == 1 ? "已切换为瀑布流模式" : "已切换为点击翻页模式");
}

static void reader_prev_cb(lv_event_t *e)
{
    (void)e;
    reader_ctx_t *ctx = s_reader_ctx;
    if (ctx && ctx->arg->cur_chapter > 0) {
        reader_goto_chapter(ctx, ctx->arg->cur_chapter - 1);
    }
}

static void reader_next_cb(lv_event_t *e)
{
    (void)e;
    reader_ctx_t *ctx = s_reader_ctx;
    if (ctx) {
        reader_goto_chapter(ctx, ctx->arg->cur_chapter + 1);
    }
}

static void reader_slider_cb(lv_event_t *e)
{
    (void)e;
    reader_ctx_t *ctx = s_reader_ctx;
    if (ctx && ctx->slider) {
        int32_t val = lv_slider_get_value(ctx->slider);
        if (val != ctx->arg->cur_chapter) {
            reader_goto_chapter(ctx, val);
        }
    }
}

static void reader_toc_picked(int32_t ch, void *c)
{
    reader_ctx_t *ctx = (reader_ctx_t *)c;
    if (ctx) {
        lv_obj_add_flag(ctx->overlay, LV_OBJ_FLAG_HIDDEN);
        reader_goto_chapter(ctx, ch);
    }
}

static void reader_toc_cb(lv_event_t *e)
{
    (void)e;
    reader_ctx_t *ctx = s_reader_ctx;
    if (ctx && ctx->arg) {
        open_toc_modal(ctx->parent, ctx->toc, ctx->arg->book_id,
                       ctx->arg->cur_chapter, reader_toc_picked, ctx);
    }
}

static void reader_src_picked(size_t new_idx, void *c)
{
    reader_ctx_t *ctx = (reader_ctx_t *)c;
    if (ctx == NULL || ctx->arg == NULL) return;
    net_status_t ns;
    net_infra_get_status(&ns);
    if (!ns.wifi_connected) {
        ui_toast_show("无网络连接，无法换源");
        return;
    }
    ctx->arg->cur_source = new_idx;
    if (ctx->arg->in_shelf) {
        novel_cache_switch_source(ctx->arg->book_id, new_idx);
    }
    toc_buf_release(ctx->toc);
    ctx->toc = NULL;
    ctx->toc_cnt = 0;
    heap_caps_free(ctx->prev_pre_text);
    ctx->prev_pre_text = NULL;
    ctx->prev_pre_idx = -1;
    heap_caps_free(ctx->next_pre_text);
    ctx->next_pre_text = NULL;
    ctx->next_pre_idx = -1;
    lv_obj_add_flag(ctx->overlay, LV_OBJ_FLAG_HIDDEN);
    ui_toast_show("已换源，重新加载章节");
    reader_goto_chapter(ctx, ctx->arg->cur_chapter);
}

static void reader_src_cb(lv_event_t *e)
{
    (void)e;
    reader_ctx_t *ctx = s_reader_ctx;
    if (ctx) {
        open_source_picker(ctx->parent, ctx->arg, reader_src_picked, ctx);
    }
}

static void reader_build(ui_page_t *page, void *arg_ptr)
{
    lv_obj_t *parent = ui_page_content(page);
    novel_open_arg_t *arg = (novel_open_arg_t *)arg_ptr;
    if (arg == NULL) return;
    reader_ctx_t *ctx = (reader_ctx_t *)psram_calloc(1, sizeof(reader_ctx_t));
    if (ctx == NULL) return;
    ctx->arg = arg;
    ctx->parent = parent;
    ctx->load_gen = 1;
    ctx->ref_cnt = 1;
    ctx->prev_pre_idx = -1;
    ctx->next_pre_idx = -1;
    ctx->wf_last_ch = arg->cur_chapter;
    ctx->read_mode = pod_config_get_int("novel_rmode", 0);
    s_reader_ctx = ctx;

    /* 章节名 x=32, y=3 (55-52), 16px #65656A */
    ctx->ch_lbl = ui_label(parent, arg->book.name, ui_font_novel_chapter(), 0x65656A);
    lv_obj_set_width(ctx->ch_lbl, 396);
    lv_label_set_long_mode(ctx->ch_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(ctx->ch_lbl, 32, 3);

    /* 正文滚动区 x=0, y=26 (78-52), w=460, h=382, 左右 pad 32 */
    ctx->scroll_box = lv_obj_create(parent);
    lv_obj_set_size(ctx->scroll_box, UI_SCREEN_W, 382);
    lv_obj_set_pos(ctx->scroll_box, 0, 26);
    lv_obj_set_scrollbar_mode(ctx->scroll_box, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_bg_opa(ctx->scroll_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ctx->scroll_box, 0, 0);
    lv_obj_set_style_pad_hor(ctx->scroll_box, 32, 0);
    lv_obj_set_style_pad_ver(ctx->scroll_box, 4, 0);
    lv_obj_set_flex_flow(ctx->scroll_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(ctx->scroll_box, 16, 0);
    lv_obj_add_event_cb(ctx->scroll_box, reader_scroll_cb, LV_EVENT_SCROLL_END, NULL);
    ui_clickable_bind(ctx->scroll_box, reader_body_click_cb);

    /* 正文 24px #FFFFFF 自动换行 行距 10 (总行高 ~34px) */
    ctx->body_lbl = ui_label_wrap(ctx->scroll_box, "正在加载章节...",
                                  ui_font_novel_body(), 0xFFFFFF, 396);
    lv_obj_set_style_text_line_space(ctx->body_lbl, 10, 0);
    ctx->wf_labels[0] = ctx->body_lbl;
    ctx->wf_count = 1;

    /* 底部阅读浮层 y=265 (317-52), 460x143, #000000, 顶部 1px #8A8A8A */
    lv_obj_t *ov = lv_obj_create(parent);
    lv_obj_remove_flag(ov, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(ov, UI_SCREEN_W, 143);
    lv_obj_set_pos(ov, 0, 265);
    lv_obj_set_style_bg_color(ov, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(ov, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ov, 1, 0);
    lv_obj_set_style_border_side(ov, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_color(ov, lv_color_hex(0x8A8A8A), 0);
    lv_obj_set_style_radius(ov, 0, 0);
    lv_obj_set_style_pad_all(ov, 0, 0);
    lv_obj_add_flag(ov, LV_OBJ_FLAG_HIDDEN);
    ctx->overlay = ov;

    lv_obj_t *prev = ui_label(ov, "上一章", ui_font_novel_title(), 0xFFFFFF);
    lv_obj_set_pos(prev, 17, 16);
    lv_obj_add_flag(prev, LV_OBJ_FLAG_CLICKABLE);
    ui_clickable_bind(prev, reader_prev_cb);

    lv_obj_t *next = ui_label(ov, "下一章", ui_font_novel_title(), 0xFFFFFF);
    lv_obj_set_pos(next, 374, 16);
    lv_obj_add_flag(next, LV_OBJ_FLAG_CLICKABLE);
    ui_clickable_bind(next, reader_next_cb);

    int32_t s_max = arg->total_chapters > 1 ? arg->total_chapters - 1 : 1;
    ctx->slider = ui_slider(ov, 250, 0, s_max, arg->cur_chapter, NULL);
    lv_obj_set_height(ctx->slider, 8);
    lv_obj_align_to(ctx->slider, prev, LV_ALIGN_OUT_RIGHT_MID, 14, 0);
    lv_obj_set_style_bg_color(ctx->slider, lv_color_hex(0x333333), LV_PART_MAIN);
    lv_obj_set_style_bg_color(ctx->slider, lv_color_hex(0xFFFFFF), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(ctx->slider, lv_color_hex(0xFFFFFF), LV_PART_KNOB);
    lv_obj_set_style_pad_all(ctx->slider, 6, LV_PART_KNOB);
    lv_obj_add_event_cb(ctx->slider, reader_slider_cb, LV_EVENT_RELEASED, NULL);

    /* 目录按钮 */
    lv_obj_t *toc_btn = lv_obj_create(ov);
    lv_obj_remove_flag(toc_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(toc_btn, 72, 72);
    lv_obj_set_pos(toc_btn, 27, 56);
    lv_obj_set_style_bg_opa(toc_btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(toc_btn, 0, 0);
    lv_obj_set_style_pad_all(toc_btn, 0, 0);
    lv_obj_t *tico = ui_label(toc_btn, LV_SYMBOL_LIST, &lv_font_montserrat_24, 0xFFFFFF);
    lv_obj_align(tico, LV_ALIGN_TOP_MID, 0, 4);
    lv_obj_t *tlbl = ui_label(toc_btn, "目录", ui_font_novel_title(), 0xFFFFFF);
    lv_obj_align(tlbl, LV_ALIGN_BOTTOM_MID, 0, -4);
    ui_clickable_bind(toc_btn, reader_toc_cb);

    /* 换源按钮 */
    lv_obj_t *src_btn = lv_obj_create(ov);
    lv_obj_remove_flag(src_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(src_btn, 72, 72);
    lv_obj_set_pos(src_btn, 120, 56);
    lv_obj_set_style_bg_opa(src_btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(src_btn, 0, 0);
    lv_obj_set_style_pad_all(src_btn, 0, 0);
    lv_obj_t *sico = ui_label(src_btn, LV_SYMBOL_REFRESH, &lv_font_montserrat_24, 0xFFFFFF);
    lv_obj_align(sico, LV_ALIGN_TOP_MID, 0, 4);
    lv_obj_t *slbl = ui_label(src_btn, "换源", ui_font_novel_title(), 0xFFFFFF);
    lv_obj_align(slbl, LV_ALIGN_BOTTOM_MID, 0, -4);
    ui_clickable_bind(src_btn, reader_src_cb);

    /* 翻页/瀑布模式切换按钮 */
    lv_obj_t *mode_btn = lv_obj_create(ov);
    lv_obj_remove_flag(mode_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(mode_btn, 72, 72);
    lv_obj_set_pos(mode_btn, 213, 56);
    lv_obj_set_style_bg_opa(mode_btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(mode_btn, 0, 0);
    lv_obj_set_style_pad_all(mode_btn, 0, 0);
    lv_obj_t *mico = ui_label(mode_btn, LV_SYMBOL_SETTINGS, &lv_font_montserrat_24, 0xFFFFFF);
    lv_obj_align(mico, LV_ALIGN_TOP_MID, 0, 4);
    ctx->mode_lbl = ui_label(mode_btn, "翻页", ui_font_novel_title(), 0xFFFFFF);
    lv_obj_align(ctx->mode_lbl, LV_ALIGN_BOTTOM_MID, 0, -4);
    ui_clickable_bind(mode_btn, reader_mode_cb);

    reader_apply_mode(ctx);

    reader_start_load(ctx, false, arg->scroll_y);
}

static void reader_on_exit(ui_page_t *page)
{
    (void)page;
    novel_cache_stop_prefetch();
    reader_ctx_t *ctx = s_reader_ctx;
    if (ctx != NULL && ctx->arg != NULL && ctx->arg->in_shelf) {
        int32_t sy = 0;
        if (ctx->read_mode == 0 && ctx->scroll_box != NULL) {
            sy = lv_obj_get_scroll_y(ctx->scroll_box);
            if (sy < 0) sy = 0;
        }
        ctx->arg->scroll_y = sy;
        novel_cache_update_progress(ctx->arg->book_id, ctx->arg->cur_chapter,
                                    (int32_t)ctx->toc_cnt, sy);
    }
}

static void reader_on_destroy(void *arg_ptr)
{
    novel_cache_stop_prefetch();
    reader_lock();
    reader_ctx_t *ctx = s_reader_ctx;
    if (ctx != NULL) {
        ctx->destroyed = true;
        s_reader_ctx = NULL;
    }
    reader_unlock();
    if (ctx != NULL) {
        reader_ctx_release(ctx);
    } else {
        heap_caps_free(arg_ptr);
    }
}

const ui_page_desc_t novel_reader_page_desc = {
    .id = "novel_reader",
    .title = "阅读",
    .build = reader_build,
    .on_exit = reader_on_exit,
    .on_destroy = reader_on_destroy,
};
