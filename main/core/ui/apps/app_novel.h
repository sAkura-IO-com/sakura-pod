/**
 * @file app_novel.h
 * @brief 小说 App 页面入口
 */
#pragma once

#include "core/ui/ui_page.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 书架首页 */
extern const ui_page_desc_t app_novel_page_desc;

/* 搜索页（临时，后续接入拼音键盘并重做 UI） */
const ui_page_desc_t *app_novel_search_desc(void);

#ifdef __cplusplus
}
#endif
