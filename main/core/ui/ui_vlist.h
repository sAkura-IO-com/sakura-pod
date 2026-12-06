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
/* 更新条目数量但尽量保留当前滚动位置（适用于流式搜索增量结果） */
void ui_vlist_update_count(ui_vlist_t *v, uint32_t count);
void ui_vlist_refresh(ui_vlist_t *v);
void ui_vlist_scroll_to(ui_vlist_t *v, uint32_t index, bool anim);

/* 单行文本：title = 主文本，right = 右侧次要文本（可为 NULL） */
void ui_vlist_set_text(lv_obj_t *row, const char *title, const char *right);

/* 双行文本：第一行 title，第二行 sub（NULL/空则隐藏第二行），right 可空 */
void ui_vlist_set_text2(lv_obj_t *row, const char *title, const char *sub,
                        const char *right);

/* 当前播放高亮：整行背景 + 标题/副标题文字一起换色 */
void ui_vlist_row_set_highlight(lv_obj_t *row, bool on);

/* 设置所有行的文本字体（例如动态内容字体 ui_font_content()）。
 * 传 NULL 恢复默认的 body/caption 字体。 */
void ui_vlist_set_text_font(ui_vlist_t *v, const lv_font_t *font);

/* 启用/暂停行标题循环滚动（离开页面时暂停以节省 LVGL 动画开销） */
void ui_vlist_set_marquee(ui_vlist_t *v, bool on);

/* 设置行间距（每行显示高度 = row_h - gap，默认 0） */
void ui_vlist_set_row_gap(ui_vlist_t *v, int32_t gap);

/* 供索引栏/圆环/定位胶囊使用 */
int32_t ui_vlist_row_height(const ui_vlist_t *v);
uint32_t ui_vlist_count(const ui_vlist_t *v);
uint32_t ui_vlist_first_index(const ui_vlist_t *v);
void ui_vlist_scroll_by(ui_vlist_t *v, int32_t dy);
bool ui_vlist_is_scrolling(const ui_vlist_t *v);

/* 调试/自测：返回池中第 i 个行对象（0..pool-1） */
lv_obj_t *ui_vlist_row(ui_vlist_t *v, uint32_t i);

/* 调试/自测：返回当前绑定到数据下标 idx 的行对象 */
lv_obj_t *ui_vlist_row_for_index(ui_vlist_t *v, uint32_t idx);

#ifdef __cplusplus
}
#endif
