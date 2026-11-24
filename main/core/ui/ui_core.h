/**
 * @file ui_core.h
 * @brief UI 框架入口
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* 在 LVGL 锁内调用：装配根屏、导航、音乐首页与懒加载子页。 */
void ui_init(void);

#ifdef __cplusplus
}
#endif
