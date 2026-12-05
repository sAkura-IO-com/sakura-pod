/**
 * @file legado_client.h
 * @brief legado-js-web 书源 HTTP 客户端（分片搜索 / 详情 / 目录 / 章节 / 封面）
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LEGADO_MAX_SOURCES_PER_BOOK 16

typedef struct {
    char id[48];
    char name[64];
    bool enabled;
} legado_source_t;

typedef struct {
    char source_id[48];
    char source_name[64];
    char book_url[256];
    char last_chapter[128];
    char cover_url[256];
} legado_book_source_ref_t;

typedef struct {
    char name[128];
    char author[64];
    char intro[512];
    char kind[48];
    char word_count[32];
    char cover_url[256];
    legado_book_source_ref_t sources[LEGADO_MAX_SOURCES_PER_BOOK];
    size_t source_count;
} legado_book_t;

typedef struct {
    char title[128];
    int32_t index;
} legado_toc_item_t;

/** 获取当前配置的 BASE URL 与 TOKEN（优先 NVS，回退编译期默认） */
void legado_client_get_config(char *base_out, size_t base_sz,
                              char *token_out, size_t token_sz);

/** 保存自定义 BASE URL 与 TOKEN 到 NVS */
void legado_client_set_config(const char *base, const char *token);

/** 拉取并缓存可用文本书源列表（PSRAM 缓存） */
esp_err_t legado_client_fetch_sources(const legado_source_t **out_sources,
                                      size_t *out_count);

/** 根据 source_id 查找书源名称（未找到返回 source_id 本身） */
const char *legado_client_source_name(const char *source_id);

/**
 * 分片搜索回调：每完成一个分片调用一次（在后台任务上下文，不可直接调 LVGL）。
 * @param books 当前已聚合去重的全部书籍数组（PSRAM，回调内只读）
 * @param count 书籍数量
 * @param done_shards 已完成分片数
 * @param total_shards 总分片数
 */
typedef void (*legado_search_cb_t)(const legado_book_t *books, size_t count,
                                   size_t done_shards, size_t total_shards,
                                   void *ctx);

/**
 * 多书源分片搜索，按 (书名, 作者) 聚合同书多源。
 * 调用方需在使用完毕后 free(*out_books)（heap_caps_free）。
 */
esp_err_t legado_client_search_sharded(const char *keyword,
                                       const volatile bool *cancel_flag,
                                       legado_search_cb_t cb, void *ctx,
                                       legado_book_t **out_books,
                                       size_t *out_count);

/** 在搜索尚未结束时线程安全地拷贝单本完整书籍详情 */
bool legado_client_search_get_live_book(size_t idx, const char *name,
                                        const char *author,
                                        legado_book_t *out_book);

/** 获取书籍详情（填充 book 的 intro / kind / word_count / cover_url 等） */
esp_err_t legado_client_fetch_detail(const char *source_id,
                                     const char *book_url,
                                     legado_book_t *io_book);

/** 获取目录列表（PSRAM 分配 *out_items，调用方用 heap_caps_free 释放） */
esp_err_t legado_client_fetch_toc(const char *source_id, const char *book_url,
                                  legado_toc_item_t **out_items,
                                  size_t *out_count);

/** 获取章节正文 UTF-8 文本（PSRAM 分配 *out_text，调用方用 heap_caps_free 释放） */
esp_err_t legado_client_fetch_chapter(const char *source_id,
                                      const char *book_url, int32_t index,
                                      char **out_text, size_t *out_len);

/** 通过 /api/cover 下载并转码为 JPEG 保存到 SD 卡路径 */
esp_err_t legado_client_download_cover(const char *cover_url,
                                       const char *dest_path);

#ifdef __cplusplus
}
#endif
