/**
 * @file ui_header.h
 * @brief 页面顶部栏：左上页面名，右上时间（全项目统一）
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UI_HEADER_H 56

/** 在 parent 顶部创建 460×56 标题栏；时间每秒刷新。 */
lv_obj_t *ui_header_create(lv_obj_t *parent, const char *title);

/** 运行中修改左侧标题。 */
void ui_header_set_title(lv_obj_t *header, const char *title);

/* 动态标题（文件夹名等）：切到带 TinyTTF 缺字回退的内容字体 */
void ui_header_set_title_font(lv_obj_t *header, const lv_font_t *font);

#ifdef __cplusplus
}
#endif
