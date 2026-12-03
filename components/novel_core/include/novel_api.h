/**
 * @file novel_api.h
 * @brief legado 小说服务业务接口（sources / search / detail / toc / chapter）
 *
 * 所有输出对象均由本模块动态分配，调用方用对应的 novel_*_free() 释放。
 * 网络请求为阻塞调用，务必放在后台任务里执行（不要占用 LVGL 线程）。
 */
#pragma once

#include <stddef.h>

#include "esp_err.h"

#include "novel_model.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 拉取书源列表。*out 为 malloc 数组，调用方 novel_sources_free。 */
esp_err_t novel_api_sources(novel_source_t **out, int *count);

/**
 * 搜索。source_ids 为外部稳定 id 列表（来自 novel_source_t.id）。
 * 结果把所有 group 的 hits 合并成一维数组，每项带 source_id/source_name。
 */
esp_err_t novel_api_search(const char *keyword,
                           const char *const *source_ids, int source_count,
                           novel_search_hit_t **out, int *count);

/** 书籍详情。out 内容由 novel_detail_free 释放。 */
esp_err_t novel_api_detail(const char *source_id, const char *book_url,
                           novel_book_detail_t *out);

/** 目录。*out 为 malloc 数组，调用方 novel_chapters_free。 */
esp_err_t novel_api_toc(const char *source_id, const char *book_url,
                        novel_chapter_t **out, int *count);

/**
 * 章节正文（index 为 chapters 数组下标）。*out_text 为 malloc 的 UTF-8 文本。
 */
esp_err_t novel_api_chapter(const char *source_id, const char *book_url,
                            int index, char **out_text);

/* ---- 释放 ---- */
void novel_sources_free(novel_source_t *arr, int count);
void novel_hits_free(novel_search_hit_t *arr, int count);
void novel_detail_free(novel_book_detail_t *d);
void novel_chapters_free(novel_chapter_t *arr, int count);

#ifdef __cplusplus
}
#endif
