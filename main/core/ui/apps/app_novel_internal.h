/**
 * @file app_novel_internal.h
 * @brief 小说 App 内部页面描述与共享辅助
 */
#pragma once

#include "core/net/legado_client.h"
#include "core/storage/novel_cache.h"
#include "core/ui/ui_page.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char book_id[20];
    legado_book_t book;
    size_t cur_source;
    int32_t cur_chapter;
    int32_t total_chapters;
    int32_t scroll_y;
    bool in_shelf;
} novel_open_arg_t;

extern const ui_page_desc_t novel_search_page_desc;
extern const ui_page_desc_t novel_detail_page_desc;
extern const ui_page_desc_t novel_reader_page_desc;

/** 分配并复制 novel_open_arg_t（PSRAM） */
novel_open_arg_t *novel_arg_from_book(const legado_book_t *book);
novel_open_arg_t *novel_arg_from_shelf(const novel_shelf_entry_t *e);
novel_open_arg_t *novel_arg_clone(const novel_open_arg_t *src);

/** 异步加载并解码 SD 卡封面到指定 lv_image 对象 */
void novel_async_load_cover(lv_obj_t *img_obj, const char *book_id,
                            const char *cover_url, bool allow_net);

#ifdef __cplusplus
}
#endif
