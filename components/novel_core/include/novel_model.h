/**
 * @file novel_model.h
 * @brief 小说数据模型（对应 legado API 的返回结构）
 *
 * 所有字符串字段均可能为 NULL（API 中字段缺失表示为 null）。
 * 这些结构由 novel_api 解析 JSON 时动态分配，用对应的 novel_*_free() 释放。
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 书源（GET /api/sources） */
typedef struct {
    char *id;
    char *name;
    char *base_url;
    char *type;        /* 书源类型（text/audio/...），可能 NULL */
    char *status;      /* 书源质量标记（如 优+++），可能 NULL */
    bool enabled;
} novel_source_t;

/** 搜索命中（GET /api/search 的 groups[].hits[]），附带来源信息 */
typedef struct {
    char *title;
    char *author;
    char *url;         /* 书籍详情页 url（详情/目录/正文都用它） */
    char *cover_url;
    char *intro;
    char *last_chapter;
    char *kind;
    char *word_count;
    char *source_id;   /* 来自所属 group */
    char *source_name;
} novel_search_hit_t;

/** 书籍详情（GET /api/detail） */
typedef struct {
    char *title;
    char *author;
    char *cover_url;
    char *intro;
    char *last_chapter;
    char *toc_url;
    char *kind;
    char *word_count;
} novel_book_detail_t;

/** 目录条目（GET /api/toc 的 chapters[]） */
typedef struct {
    char *name;
    char *url;
    bool is_volume;    /* 卷标题（非正文），列表可置灰或跳过 */
    bool is_vip;
    bool is_pay;
} novel_chapter_t;

#ifdef __cplusplus
}
#endif
