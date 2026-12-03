/**
 * @file novel_book_cache.h
 * @brief 书籍级缓存：详情 / 目录 / 章节正文（存 SD 缓存根目录）。
 *
 * 依赖 novel_cache_set_root()（未设置则读写失败，返回失败，上层退化为纯网络）。
 */
#pragma once

#include <stdbool.h>

#include "novel_model.h"

#ifdef __cplusplus
extern "C" {
#endif

int novel_book_detail_save(const char *source_id, const char *url,
                           const novel_book_detail_t *d);
/** 命中返回 0 并回填；未命中/失败 <0。 */
int novel_book_detail_load(const char *source_id, const char *url,
                           novel_book_detail_t *out);

int novel_book_toc_save(const char *source_id, const char *url,
                        const novel_chapter_t *ch, int n);
int novel_book_toc_load(const char *source_id, const char *url,
                        novel_chapter_t **out, int *count);

int novel_book_chapter_save(const char *source_id, const char *url, int index,
                            const char *text);
int novel_book_chapter_load(const char *source_id, const char *url, int index,
                            char **out_text);

#ifdef __cplusplus
}
#endif
