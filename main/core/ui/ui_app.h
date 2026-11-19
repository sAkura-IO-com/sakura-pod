/**
 * @file ui_app.h
 * @brief 应用入口注册表（应用列表、控制中心、桌面入口共用）
 *
 * 新增应用：
 *   1. 写一个 ui_page_desc_t（build/on_enter/...）；
 *   2. 在 ui_app.c 的表里加一行；
 *   3. 需要硬件能力时只 include "core/api/pod.h"。
 *
 * page == NULL 表示占位（灰显、不可点击）。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/ui/ui_page.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UI_APP_LAYOUT_LIST = 0,   /* 单列 88px 行 */
    UI_APP_LAYOUT_GRID = 1,   /* 3 列网格（默认） */
} ui_app_layout_t;

typedef struct {
    const char *id;
    const char *name;
    const char *icon;                 /* LV_SYMBOL_* */
    uint32_t color_a;                 /* 图标渐变起色 */
    uint32_t color_b;                 /* 图标渐变止色 */
    const ui_page_desc_t *page;       /* NULL = 占位 */
} ui_app_entry_t;

const ui_app_entry_t *ui_apps_all(size_t *count);
const ui_app_entry_t *ui_app_find(const char *id);

/* 打开应用页；page == NULL 返回 false。 */
bool ui_app_open(const ui_app_entry_t *app);

/* 应用列表布局（Phase 3 会接到 config_store 持久化）。 */
ui_app_layout_t ui_app_layout(void);
void ui_app_set_layout(ui_app_layout_t layout);

#ifdef __cplusplus
}
#endif
