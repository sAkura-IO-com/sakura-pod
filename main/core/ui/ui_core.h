/**
 * @file ui_core.h
 * @brief UI 框架入口
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* 在 LVGL 锁内调用：装配根屏、导航、三页壳与首页。
 * 前置：ui_font_init() 与 ui_theme_init(disp) 已完成。 */
void ui_init(void);

#ifdef __cplusplus
}
#endif
