/**
 * @file novel_cache.h
 * @brief 小说 SD 卡全量缓存（书架 / 封面 / 详情 / 目录 / 章节）与阅读前后预缓存
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "core/net/legado_client.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char book_id[20]; /* FNV-1a 64-bit hex */
    legado_book_t book;
    size_t cur_source;
    int32_t cur_chapter;
    int32_t total_chapters;
    int32_t scroll_y;
} novel_shelf_entry_t;

/** 根据书名和作者生成稳定 book_id（16位 hex + '\0'） */
void novel_cache_make_id(const char *name, const char *author,
                         char *out_id, size_t out_sz);

/** 读取书架列表（PSRAM 分配 *out_entries，调用方 heap_caps_free） */
esp_err_t novel_cache_shelf_load(novel_shelf_entry_t **out_entries,
                                 size_t *out_count);

/** 判断书籍是否已在书架中（若在且 out_entry != NULL，填充之） */
bool novel_cache_shelf_find(const char *book_id, novel_shelf_entry_t *out_entry);

/** 加入或更新书架条目，并持久化到 /sdcard/novel/bookshelf.json */
esp_err_t novel_cache_shelf_upsert(const novel_shelf_entry_t *entry);

/** 从书架移除并删除其 SD 卡缓存目录 */
esp_err_t novel_cache_shelf_remove(const char *book_id);

/** 更新阅读进度（当前章 / 总章数 / 滚动位置） */
esp_err_t novel_cache_update_progress(const char *book_id, int32_t cur_chapter,
                                      int32_t total_chapters, int32_t scroll_y);

/** 换源：更新 cur_source，清空旧目录与章节缓存 */
esp_err_t novel_cache_switch_source(const char *book_id, size_t new_source_idx);

/** 获取本地封面路径；若本地不存在且 cover_url 非空，可选从网络下载缓存 */
bool novel_cache_get_cover(const char *book_id, const char *cover_url,
                           bool allow_net, char *out_path, size_t path_sz);

/** 读取目录（优先 SD 卡缓存，缺失时拉取网络并缓存） */
esp_err_t novel_cache_load_toc(const char *book_id, const char *source_id,
                               const char *book_url, bool force_net,
                               legado_toc_item_t **out_items,
                               size_t *out_count);

/** 读取章节正文（优先 SD 卡缓存，缺失时拉取网络并缓存） */
esp_err_t novel_cache_load_chapter(const char *book_id, const char *source_id,
                                   const char *book_url, int32_t index,
                                   char **out_text, size_t *out_len);

/** 仅从 SD 卡本地缓存读取章节正文（不触发网络请求） */
esp_err_t novel_cache_load_chapter_cached(const char *book_id, int32_t index,
                                          char **out_text, size_t *out_len);

/** 查询指定章节是否已缓存在 SD 卡 */
bool novel_cache_is_chapter_cached(const char *book_id, int32_t index);

/** 一次遍历 chapters 目录填充已缓存章节位图（供目录虚拟列表零 I/O 渲染） */
void novel_cache_scan_cached_chapters(const char *book_id, uint8_t *out_bits,
                                      size_t total_chapters);

/** 查询并清除书架变更标记（用于返回书架时按需刷新） */
bool novel_cache_shelf_consume_dirty(void);

/**
 * 启动/更新后台预缓存任务：以 center_idx 为中心，优先缓存前后未读章节，
 * 再逐步扩展直到整本书缓存完毕。
 */
void novel_cache_start_prefetch(const char *book_id, const char *source_id,
                                const char *book_url, int32_t center_idx,
                                int32_t total_chapters);

/** 停止当前预缓存任务 */
void novel_cache_stop_prefetch(void);

#ifdef __cplusplus
}
#endif
