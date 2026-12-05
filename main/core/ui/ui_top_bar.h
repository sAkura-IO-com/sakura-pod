/**
 * @file ui_top_bar.h
 * @brief 新版全局顶部状态栏（时间 + 居中白色灵动岛占位 + WiFi/电量）
 *
 * 尺寸与布局严格对齐 Figma 4:153（y=4, 460x48；整体预留高度 UI_TOP_BAR_H=52）。
 * 原 ui_header.c 与 ui_status_bar.c 保留不删作备用。
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UI_TOP_BAR_Y 4
#define UI_TOP_BAR_H 48
#define UI_TOP_BAR_TOTAL_H 52

/**
 * 创建全局顶部状态栏，并绑定顶部下拉呼出控制中心手势。
 * @param parent 父容器（通常为页面 screen）
 */
lv_obj_t *ui_top_bar_create(lv_obj_t *parent);

#ifdef __cplusplus
}
#endif
