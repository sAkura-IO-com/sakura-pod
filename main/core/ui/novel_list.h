/**
 * @file novel_list.h
 * @brief 富行窗口化列表：左封面 + 右标题/副标题，只复用视口内固定行对象。
 */
#pragma once

#include <stdint.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct novel_list novel_list_t;

typedef void (*novel_list_bind_cb_t)(lv_obj_t *row, uint32_t idx, void *ctx);
typedef void (*novel_list_click_cb_t)(uint32_t idx, void *ctx);

novel_list_t *novel_list_create(lv_obj_t *parent, int32_t w, int32_t h,
                                int32_t row_h, uint32_t count,
                                novel_list_bind_cb_t bind,
                                novel_list_click_cb_t click, void *ctx);

void novel_list_set_count(novel_list_t *v, uint32_t count);
void novel_list_refresh(novel_list_t *v);

/* bind 回调里用：获取行的封面 image / 标题 label / 副标题 label */
lv_obj_t *novel_list_row_cover(lv_obj_t *row);
lv_obj_t *novel_list_row_title(lv_obj_t *row);
lv_obj_t *novel_list_row_sub(lv_obj_t *row);

#ifdef __cplusplus
}
#endif
