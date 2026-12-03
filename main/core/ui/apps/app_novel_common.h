/**
 * @file app_novel_common.h
 * @brief 小说 App 页面间共享：书籍引用结构 + 各页面入口
 *
 * ui_page_open() 的 arg 统一传 novel_book_ref_t*（或阅读页的包装结构），
 * 页面 on_destroy 负责 free。
 */
#pragma once

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/ui/ui_page.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char source_id[80];
    char book_url[768];
    char title[128];
} novel_book_ref_t;

static inline novel_book_ref_t *novel_ref_new(const char *src, const char *url,
                                              const char *title)
{
    novel_book_ref_t *r = (novel_book_ref_t *)calloc(1, sizeof(*r));
    if (r == NULL) {
        return NULL;
    }
    if (src != NULL) {
        snprintf(r->source_id, sizeof(r->source_id), "%s", src);
    }
    if (url != NULL) {
        snprintf(r->book_url, sizeof(r->book_url), "%s", url);
    }
    if (title != NULL) {
        snprintf(r->title, sizeof(r->title), "%s", title);
    }
    return r;
}

static inline novel_book_ref_t *novel_ref_dup(const novel_book_ref_t *r)
{
    if (r == NULL) {
        return NULL;
    }
    return novel_ref_new(r->source_id, r->book_url, r->title);
}

/* 阅读页参数：书籍引用 + 章节下标 */
typedef struct {
    novel_book_ref_t ref;
    int index;
    int page;
} novel_reader_arg_t;

/* 页面入口 */
const ui_page_desc_t *app_novel_detail_desc(void);
const ui_page_desc_t *app_novel_toc_desc(void);
const ui_page_desc_t *app_novel_reader_desc(void);

#ifdef __cplusplus
}
#endif
