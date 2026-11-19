/**
 * @file page_home.h
 * @brief 首页（横向 3 页：表盘 / 活动 / 快捷卡片）
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 在横向 pager 里创建 3 个子页，并在 pager 的父对象上放分页圆点。 */
void page_home_build(lv_obj_t *pager);

#ifdef __cplusplus
}
#endif
