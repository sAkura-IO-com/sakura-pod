/**
 * @file ui_status_bar.h
 * @brief 顶部状态栏：时间 / 页面标题 / 电量，同时作为控制中心下拉触发区
 */
#pragma once

#include <stdint.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

void ui_status_bar_create(lv_obj_t *parent);

/* 音量变化时在左侧临时显示音量档位（3 秒后恢复时间） */
void ui_status_bar_flash_volume(uint8_t level);

#ifdef __cplusplus
}
#endif
