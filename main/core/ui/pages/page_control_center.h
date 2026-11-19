/**
 * @file page_control_center.h
 * @brief 控制中心（首页下拉）：WiFi/蓝牙/勿扰/省电 + 亮度/音量
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 首次露出时构建（惰性）。重复调用无副作用。 */
void page_control_center_ensure(lv_obj_t *page);

#ifdef __cplusplus
}
#endif
