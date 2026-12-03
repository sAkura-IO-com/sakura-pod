/**
 * @file novel_font.h
 * @brief 从 dict 分区空闲区加载「小说专用预烘焙中文字体」(LVGL binfont)。
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 加载并返回小说正文字体；未烧录/失败返回 NULL。幂等。 */
lv_font_t *novel_font_get(void);

#ifdef __cplusplus
}
#endif
