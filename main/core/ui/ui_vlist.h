/**
 * @file ui_vlist.h
 * @brief 窗口化滚动列表：只创建视口内固定数量的行对象，按滚动位置重绑数据
 *
 * 适合几千首歌曲/大目录：对象数恒定（约 10 行），内存与布局开销与数据量无关。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_vlist ui_vlist_t;

typedef void (*ui_vlist_bind_cb_t)(lv_obj_t *row, uint32_t index, void *ctx);
typedef void (*ui_vlist_click_cb_t)(uint32_t index, void *ctx);

ui_vlist_t *ui_vlist_create(lv_obj_t *parent, int32_t w, int32_t h,
                            int32_t row_h, uint32_t count,
                            ui_vlist_bind_cb_t bind,
                            ui_vlist_click_cb_t click, void *ctx);

void ui_vlist_set_count(ui_vlist_t *v, uint32_t count);
void ui_vlist_refresh(ui_vlist_t *v);
void ui_vlist_scroll_to(ui_vlist_t *v, uint32_t index, bool anim);

/* 行内文本设置：left = 主文本，right = 右侧次要文本（可为 NULL） */
void ui_vlist_set_text(lv_obj_t *row, const char *left, const char *right);

/* 设置所有行的文本字体（例如动态内容字体 ui_font_content()）。
 * 传 NULL 恢复默认的 body/caption 字体。 */
void ui_vlist_set_text_font(ui_vlist_t *v, const lv_font_t *font);

#ifdef __cplusplus
}
#endif
