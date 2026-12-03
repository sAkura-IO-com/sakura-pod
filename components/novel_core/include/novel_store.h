/**
 * @file novel_store.h
 * @brief 本地书架 + 阅读进度（持久化到缓存根目录的 shelf.json）
 *
 * 无 SD 卡时上层不应调用（不设置 cache root 即读写失败）。
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char source_id[80];
    char url[768];
    char title[128];
    char author[64];
    char cover_url[256];
    int chapter_index; /* 读到第几章（chapters 数组下标） */
    int page;          /* 本章读到第几页 */
} novel_shelf_book_t;

/** 加载书架（malloc 数组，调用方 free）。成功返回数量（0=空），<0 失败。 */
int novel_store_load(novel_shelf_book_t **arr, int *count);

/** 覆盖保存整个书架。成功 0。 */
int novel_store_save(const novel_shelf_book_t *arr, int count);

/** 加入书架（按 url 去重）。已存在返回 0。*/
int novel_store_add(const novel_shelf_book_t *book);

/** 从书架移除（按 url）。*/
int novel_store_remove(const char *url);

/** 判断是否已在书架。*/
bool novel_store_has(const char *url);

/** 更新阅读进度（按 url）。不存在返回 -1。*/
int novel_store_update_progress(const char *url, int chapter, int page);

/** 查询进度；找到返回 0 并回填。*/
int novel_store_get_progress(const char *url, int *chapter, int *page);

#ifdef __cplusplus
}
#endif
