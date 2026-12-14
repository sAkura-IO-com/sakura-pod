/**
 * @file page_app_list.h
 * @brief 应用列表（首页上滑）：3 列网格 / 单列列表，纵向滚动
 */
#pragma once

#include "core/ui/ui_app.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 首次露出时构建（惰性）。重复调用无副作用。 */
void page_app_list_ensure(lv_obj_t *page);

/* 重建 UI 时清掉静态控件指针，避免指向已删除对象。 */
void page_app_list_reset(void);

/* 切换布局并重建（网格 / 列表）。 */
void page_app_list_set_layout(ui_app_layout_t layout);

/* 应用注册表变化后重建内容。 */
void page_app_list_refresh(void);

#ifdef __cplusplus
}
#endif
