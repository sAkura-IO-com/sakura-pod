/**
 * @file app_novel_reader.c
 * @brief 阅读页：全屏、分页、点击分区翻页、中间呼出控制栏、章节缓存+预取、进度记忆。
 *
 * 点击分区：左 40% 上一页 / 中 20% 呼出或隐藏控制栏 / 右 40% 下一页。
 */
#include "core/ui/apps/app_novel_common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/api/pod_fs.h"
#include "core/api/pod_ui.h"
#include "core/ui/ui_font.h"
#include "core/ui/ui_header.h"
#include "core/ui/ui_page.h"
#include "core/ui/ui_theme.h"
#include "core/ui/ui_widget.h"
#include "core/utils/task_psram.h"

#include "novel_api.h"
#include "novel_book_cache.h"
#include "novel_cache.h"
#include "novel_log.h"
#include "novel_store.h"

static const char *TAG = "app_novel_reader";

#define READ_PAD UI_PAGE_PAD_X
#define CHAR_W 24
#define LINE_H 32

static novel_reader_arg_t *s_arg;
static char *s_text;
static int *s_pages;
static int s_page_count;
static int s_cur_page;
static char *s_sub;
static size_t s_sub_cap;
static volatile bool s_alive;

static lv_obj_t *s_text_label;
static lv_obj_t *s_title_label;
static lv_obj_t *s_top_bar;
static lv_obj_t *s_bot_bar;
static lv_obj_t *s_page_label;
static bool s_ctrl_visible;
static int s_chars_per_line;
static int s_lines_per_page;
static volatile bool s_prefetch_running;
static volatile bool s_cache_stop;

static void prefetch_next(void);

static void set_cache_root(void)
{
    if (pod_fs_ready()) {
        char p[80];
        snprintf(p, sizeof(p), "%s/novel", pod_fs_root());
        novel_cache_set_root(p);
    }
}

static int utf8_bytes(unsigned char c)
{
    if (c < 0x80) return 1;
    if ((c >> 5) == 0x6) return 2;
    if ((c >> 4) == 0xE) return 3;
    if ((c >> 3) == 0x1E) return 4;
    return 1;
}

static void paginate(const char *text)
{
    free(s_pages);
    s_pages = NULL;
    s_page_count = 0;
    if (text == NULL) {
        return;
    }
    size_t total = strlen(text);
    int cap = 16;
    s_pages = (int *)malloc((size_t)cap * sizeof(int));
    if (s_pages == NULL) {
        return;
    }
    int count = 1;
    s_pages[0] = 0;
    int col = 0, line = 0;
    size_t i = 0;
    while (i < total) {
        unsigned char c = (unsigned char)text[i];
        if (c == '\n') {
            i++;
            col = 0;
            line++;
            if (line >= s_lines_per_page) {
                line = 0;
                if (count < cap) {
                    s_pages[count++] = (int)i;
                } else {
                    int *np = realloc(s_pages, (size_t)(cap * 2) * sizeof(int));
                    if (np == NULL) break;
                    s_pages = np;
                    cap *= 2;
                    s_pages[count++] = (int)i;
                }
            }
            continue;
        }
        int bl = utf8_bytes(c);
        if (i + (size_t)bl > total) {
            bl = 1;
        }
        i += (size_t)bl;
        col++;
        if (col >= s_chars_per_line) {
            col = 0;
            line++;
            if (line >= s_lines_per_page) {
                line = 0;
                if (count < cap) {
                    s_pages[count++] = (int)i;
                } else {
                    int *np = realloc(s_pages, (size_t)(cap * 2) * sizeof(int));
                    if (np == NULL) break;
                    s_pages = np;
                    cap *= 2;
                    s_pages[count++] = (int)i;
                }
            }
        }
    }
    s_page_count = count;
}

static void save_progress(void)
{
    if (s_arg != NULL) {
        novel_store_update_progress(s_arg->ref.book_url, s_arg->index, s_cur_page);
    }
}

static void render_page(void)
{
    if (s_text == NULL || s_page_count <= 0 || s_text_label == NULL) {
        return;
    }
    if (s_cur_page < 0) s_cur_page = 0;
    if (s_cur_page >= s_page_count) s_cur_page = s_page_count - 1;
    int start = s_pages[s_cur_page];
    int end = (s_cur_page + 1 < s_page_count) ? s_pages[s_cur_page + 1]
                                              : (int)strlen(s_text);
    size_t len = (size_t)(end - start);
    if (len + 1 > s_sub_cap) {
        char *np = (char *)realloc(s_sub, len + 1);
        if (np == NULL) return;
        s_sub = np;
        s_sub_cap = len + 1;
    }
    memcpy(s_sub, s_text + start, len);
    s_sub[len] = '\0';
    lv_label_set_text(s_text_label, s_sub);
    lv_obj_scroll_to_y(lv_obj_get_parent(s_text_label), 0, LV_ANIM_OFF);
    if (s_page_label != NULL) {
        char b[32];
        snprintf(b, sizeof(b), "%d/%d", s_cur_page + 1, s_page_count);
        lv_label_set_text(s_page_label, b);
    }
    if (s_title_label != NULL) {
        char b[40];
        snprintf(b, sizeof(b), "第 %d 章", s_arg != NULL ? s_arg->index + 1 : 1);
        lv_label_set_text(s_title_label, b);
    }
}

typedef struct {
    novel_book_ref_t ref;
    int base;
} pref_arg_t;

static void prefetch_job(void *arg)
{
    pref_arg_t *p = (pref_arg_t *)arg;
    int base = p->base;
    novel_chapter_t *ch = NULL;
    int n = 0;
    if (novel_book_toc_load(p->ref.source_id, p->ref.book_url, &ch, &n) != 0) {
        if (novel_api_toc(p->ref.source_id, p->ref.book_url, &ch, &n) == ESP_OK &&
            pod_fs_ready()) {
            novel_book_toc_save(p->ref.source_id, p->ref.book_url, ch, n);
        }
    }
    if (n <= 0) {
        novel_chapters_free(ch, n);
        s_prefetch_running = false;
        free(p);
        vTaskDelete(NULL);
        return;
    }
    NOVEL_LOGI(TAG, "full-book cache start: %d chapters, base=%d", n, base);
    int done = 0;
    for (int pass = 0; pass < 2; pass++) {
        int start = (pass == 0) ? base + 1 : 0;
        int end = (pass == 0) ? n : base;
        for (int idx = start; idx < end; idx++) {
            if (s_cache_stop) {
                goto done;
            }
            char *txt = NULL;
            if (novel_book_chapter_load(p->ref.source_id, p->ref.book_url, idx,
                                        &txt) == 0) {
                free(txt);
                continue;
            }
            if (novel_api_chapter(p->ref.source_id, p->ref.book_url, idx, &txt) ==
                    ESP_OK &&
                txt != NULL) {
                if (pod_fs_ready()) {
                    novel_book_chapter_save(p->ref.source_id, p->ref.book_url, idx,
                                            txt);
                }
                free(txt);
                done++;
                if (done % 5 == 0) {
                    NOVEL_LOGI(TAG, "full-book cache progress: %d chapters", done);
                }
            }
        }
    }
done:
    novel_chapters_free(ch, n);
    NOVEL_LOGI(TAG, "full-book cache stop (cached %d)", done);
    s_prefetch_running = false;
    free(p);
    vTaskDelete(NULL);
}

typedef struct {
    char *text;
    int page;
    int index;
} chap_res_t;

static void apply_text_cb(void *p)
{
    chap_res_t *r = (chap_res_t *)p;
    if (!s_alive || s_arg == NULL || r->index != s_arg->index) {
        free(r->text);
        free(r);
        return;
    }
    free(s_text);
    s_text = r->text;
    paginate(s_text);
    s_cur_page = r->page < 0 ? s_page_count - 1 : r->page;
    NOVEL_LOGI(TAG, "chapter %d loaded: %d pages", r->index, s_page_count);
    render_page();
    save_progress();
    free(r);
}

typedef struct {
    char source_id[80];
    char book_url[768];
    int index;
    int page;
} fetch_arg_t;

static void fetch_job(void *arg)
{
    fetch_arg_t *a = (fetch_arg_t *)arg;
    char *txt = NULL;
    if (novel_api_chapter(a->source_id, a->book_url, a->index, &txt) == ESP_OK &&
        txt != NULL) {
        if (pod_fs_ready()) {
            novel_book_chapter_save(a->source_id, a->book_url, a->index, txt);
        }
        chap_res_t *r = (chap_res_t *)malloc(sizeof(*r));
        if (r != NULL) {
            r->text = txt;
            r->page = a->page;
            r->index = a->index;
            lv_async_call(apply_text_cb, r);
        } else {
            free(txt);
        }
    }
    free(a);
    vTaskDelete(NULL);
}

static void load_chapter(int index, int page)
{
    if (!s_alive || s_arg == NULL || index < 0) {
        return;
    }
    s_arg->index = index;
    s_cur_page = page < 0 ? 0 : page;
    char *txt = NULL;
    if (novel_book_chapter_load(s_arg->ref.source_id, s_arg->ref.book_url, index,
                                &txt) == 0) {
        NOVEL_LOGI(TAG, "chapter %d: cache hit", index);
        free(s_text);
        s_text = txt;
        paginate(s_text);
        if (s_cur_page < 0) s_cur_page = 0;
        if (page < 0) s_cur_page = s_page_count - 1;
        render_page();
        save_progress();
        return;
    }
    /* 无缓存 → 后台拉取 */
    NOVEL_LOGI(TAG, "chapter %d: cache miss -> network", index);
    if (s_text_label != NULL) {
        lv_label_set_text(s_text_label, "加载中…");
    }
    fetch_arg_t *a = (fetch_arg_t *)calloc(1, sizeof(*a));
    if (a != NULL) {
        snprintf(a->source_id, sizeof(a->source_id), "%s", s_arg->ref.source_id);
        snprintf(a->book_url, sizeof(a->book_url), "%s", s_arg->ref.book_url);
        a->index = index;
        a->page = page;
        task_create_psram_stack(fetch_job, "novel_chap", 8192, a, 4, NULL, 1);
    }
}

static void prefetch_next(void)
{
    if (s_arg == NULL || s_prefetch_running) {
        return;
    }
    s_prefetch_running = true;
    pref_arg_t *p = (pref_arg_t *)malloc(sizeof(*p));
    if (p != NULL) {
        p->ref = s_arg->ref;
        p->base = s_arg->index;
        task_create_psram_stack(prefetch_job, "novel_pref", 8192, p, 3, NULL, 1);
    } else {
        s_prefetch_running = false;
    }
}

static void next_page(void)
{
    if (s_cur_page + 1 < s_page_count) {
        s_cur_page++;
        render_page();
        save_progress();
    } else {
        load_chapter(s_arg->index + 1, 0);
    }
}

static void prev_page(void)
{
    if (s_cur_page > 0) {
        s_cur_page--;
        render_page();
        save_progress();
    } else if (s_arg->index > 0) {
        load_chapter(s_arg->index - 1, -1);
    }
}

static void left_cb(lv_event_t *e) { (void)e; prev_page(); }
static void right_cb(lv_event_t *e) { (void)e; next_page(); }

static void toggle_ctrl(void)
{
    s_ctrl_visible = !s_ctrl_visible;
    if (s_ctrl_visible) {
        lv_obj_remove_flag(s_top_bar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_bot_bar, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_top_bar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_bot_bar, LV_OBJ_FLAG_HIDDEN);
    }
}

static void mid_cb(lv_event_t *e) { (void)e; toggle_ctrl(); }

static void back_shelf_cb(lv_event_t *e)
{
    (void)e;
    save_progress();
    ui_page_close(); /* 关阅读页 */
    while (ui_page_is_open()) {
        const char *t = ui_page_current_title();
        if (t != NULL && strcmp(t, "小说") == 0) {
            break;
        }
        if (!ui_page_close()) {
            break;
        }
    }
}

static void open_toc_cb(lv_event_t *e)
{
    (void)e;
    if (s_arg != NULL) {
        novel_book_ref_t *r = novel_ref_dup(&s_arg->ref);
        if (r != NULL) {
            ui_page_open(app_novel_toc_desc(), r);
        }
    }
}

static void open_detail_cb(lv_event_t *e)
{
    (void)e;
    if (s_arg != NULL) {
        novel_book_ref_t *r = novel_ref_dup(&s_arg->ref);
        if (r != NULL) {
            ui_page_open(app_novel_detail_desc(), r);
        }
    }
}

static void prev_chap_cb(lv_event_t *e)
{
    (void)e;
    if (s_arg->index > 0) {
        load_chapter(s_arg->index - 1, 0);
    }
}

static void next_chap_cb(lv_event_t *e)
{
    (void)e;
    load_chapter(s_arg->index + 1, 0);
}

static void make_zone(lv_obj_t *parent, int32_t x, int32_t w, lv_event_cb_t cb)
{
    lv_obj_t *z = lv_obj_create(parent);
    lv_obj_set_size(z, w, UI_SCREEN_H);
    lv_obj_set_pos(z, x, 0);
    lv_obj_set_style_bg_opa(z, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(z, 0, 0);
    lv_obj_set_style_radius(z, 0, 0);
    lv_obj_remove_flag(z, LV_OBJ_FLAG_SCROLLABLE);
    ui_clickable_bind(z, cb);
}

static void reader_build(ui_page_t *page, void *arg)
{
    s_alive = true;
    s_arg = (novel_reader_arg_t *)arg;
    s_text = NULL;
    s_pages = NULL;
    s_page_count = 0;
    s_cur_page = s_arg != NULL ? s_arg->page : 0;
    s_ctrl_visible = false;
    set_cache_root();

    int usable_w = UI_SCREEN_W - 2 * READ_PAD;
    int usable_h = UI_SCREEN_H - 2 * READ_PAD;
    s_chars_per_line = usable_w / CHAR_W;
    s_lines_per_page = usable_h / LINE_H;
    if (s_chars_per_line < 1) s_chars_per_line = 1;
    if (s_lines_per_page < 1) s_lines_per_page = 1;

    /* 全屏：隐藏 header，内容铺满 */
    lv_obj_t *parent = ui_page_content(page);
    lv_obj_t *scr = ui_page_screen(page);
    if (scr != NULL && parent != NULL) {
        uint32_t n = lv_obj_get_child_count(scr);
        for (uint32_t i = 0; i < n; i++) {
            lv_obj_t *c = lv_obj_get_child(scr, i);
            if (c != parent && lv_obj_get_height(c) == UI_HEADER_H) {
                lv_obj_add_flag(c, LV_OBJ_FLAG_HIDDEN);
            }
        }
        lv_obj_set_size(parent, UI_SCREEN_W, UI_SCREEN_H);
        lv_obj_set_pos(parent, 0, 0);
    }

    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_pos(root, 0, 0);
    lv_obj_set_style_bg_color(root, lv_color_hex(UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_radius(root, 0, 0);
    lv_obj_set_style_pad_all(root, 0, 0);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    const lv_font_t *content = ui_font_novel();
    if (content == NULL) {
        content = ui_font_body();
    }
    s_text_label = lv_label_create(root);
    lv_obj_set_pos(s_text_label, READ_PAD, READ_PAD);
    lv_obj_set_width(s_text_label, usable_w);
    lv_obj_set_style_text_font(s_text_label, content, 0);
    lv_obj_set_style_text_color(s_text_label, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_label_set_long_mode(s_text_label, LV_LABEL_LONG_WRAP);

    /* 点击分区 */
    make_zone(root, 0, UI_SCREEN_W * 40 / 100, left_cb);
    make_zone(root, UI_SCREEN_W * 40 / 100, UI_SCREEN_W * 20 / 100, mid_cb);
    make_zone(root, UI_SCREEN_W * 60 / 100, UI_SCREEN_W * 40 / 100, right_cb);

    /* 顶部控制栏 */
    s_top_bar = lv_obj_create(root);
    lv_obj_set_size(s_top_bar, UI_SCREEN_W, 56);
    lv_obj_set_pos(s_top_bar, 0, 0);
    lv_obj_set_style_bg_color(s_top_bar, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(s_top_bar, LV_OPA_90, 0);
    lv_obj_set_style_border_width(s_top_bar, 0, 0);
    lv_obj_set_style_radius(s_top_bar, 0, 0);
    lv_obj_set_style_pad_all(s_top_bar, 4, 0);
    lv_obj_set_style_pad_column(s_top_bar, 8, 0);
    lv_obj_set_flex_flow(s_top_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_top_bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(s_top_bar, LV_OBJ_FLAG_SCROLLABLE);
    ui_button(s_top_bar, "书架", 84, 48, back_shelf_cb);
    ui_button(s_top_bar, "目录", 84, 48, open_toc_cb);
    ui_button(s_top_bar, "详情", 84, 48, open_detail_cb);
    s_title_label = ui_label(s_top_bar, "阅读", ui_font_novel(), UI_COLOR_TEXT);

    /* 底部控制栏 */
    s_bot_bar = lv_obj_create(root);
    lv_obj_set_size(s_bot_bar, UI_SCREEN_W, 60);
    lv_obj_set_pos(s_bot_bar, 0, UI_SCREEN_H - 60);
    lv_obj_set_style_bg_color(s_bot_bar, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(s_bot_bar, LV_OPA_90, 0);
    lv_obj_set_style_border_width(s_bot_bar, 0, 0);
    lv_obj_set_style_radius(s_bot_bar, 0, 0);
    lv_obj_set_style_pad_all(s_bot_bar, 6, 0);
    lv_obj_set_style_pad_column(s_bot_bar, 12, 0);
    lv_obj_set_flex_flow(s_bot_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_bot_bar, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(s_bot_bar, LV_OBJ_FLAG_SCROLLABLE);
    ui_button(s_bot_bar, "上一章", 130, 48, prev_chap_cb);
    s_page_label = ui_label(s_bot_bar, "", ui_font_novel(), UI_COLOR_TEXT_2);
    ui_button(s_bot_bar, "下一章", 130, 48, next_chap_cb);

    lv_obj_add_flag(s_top_bar, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_bot_bar, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_top_bar);
    lv_obj_move_foreground(s_bot_bar);

    load_chapter(s_arg != NULL ? s_arg->index : 0, s_arg != NULL ? s_arg->page : 0);
    s_cache_stop = false;
    prefetch_next();
}

static void reader_exit(ui_page_t *page)
{
    (void)page;
    s_cache_stop = true;
    s_prefetch_running = false;
    if (s_alive) {
        save_progress();
    }
    s_alive = false;
    free(s_text);
    s_text = NULL;
    free(s_pages);
    s_pages = NULL;
    s_page_count = 0;
    free(s_sub);
    s_sub = NULL;
    s_sub_cap = 0;
    s_arg = NULL;
    s_text_label = s_title_label = s_top_bar = s_bot_bar = s_page_label = NULL;
}

static void reader_destroy(void *arg)
{
    free(arg);
}

static const ui_page_desc_t s_desc = {
    .id = "novel_reader",
    .title = "阅读",
    .build = reader_build,
    .on_exit = reader_exit,
    .on_destroy = reader_destroy,
};

const ui_page_desc_t *app_novel_reader_desc(void)
{
    return &s_desc;
}
