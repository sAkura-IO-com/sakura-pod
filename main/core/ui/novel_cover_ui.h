/**
 * @file novel_cover_ui.h
 * @brief 封面异步加载到 lv_image 控件（后台下载/解码，回主线程设置）。
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 首次调用自动初始化后台任务。 */
void novel_cover_ui_init(void);

/** 请求把 cover_url 的封面加载到 img（lv_image 对象，尺寸需已设置）。异步。 */
void novel_cover_ui_request(lv_obj_t *img, const char *cover_url);

#ifdef __cplusplus
}
#endif
