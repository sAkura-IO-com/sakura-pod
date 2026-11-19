/**
 * @file ui_theme.h
 * @brief 设计 token 与共享样式（纯黑底、深灰分层、大圆角、大触摸目标）
 *
 * 页面代码只引用 token 和 ui_style_*，不要对单个对象调用
 * lv_obj_set_style_*：每个对象派生样式会额外分配并拖慢布局。
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 颜色 */
#define UI_COLOR_BG         0x000000  /* AMOLED 纯黑省电 */
#define UI_COLOR_SURFACE    0x141414  /* 卡片/瓷砖：灰阶 1 */
#define UI_COLOR_SURFACE_2  0x232323  /* 按下态/二级面：灰阶 2 */
#define UI_COLOR_TEXT       0xFFFFFF
#define UI_COLOR_TEXT_2     0xA0A0A0
#define UI_COLOR_TEXT_3     0x6C6C6C
#define UI_COLOR_ACCENT     0x0A84FF  /* 强调色（非背景元素） */
#define UI_COLOR_ACTIVE     0x333333  /* 控制中心开启瓷砖背景 */
#define UI_COLOR_SUCCESS    0x30D158
#define UI_COLOR_WARN       0xFF9F0A
#define UI_COLOR_DANGER     0xFF453A

/* 圆角 */
#define UI_RADIUS_TILE      30
#define UI_RADIUS_CARD      32
#define UI_RADIUS_BUTTON    LV_RADIUS_CIRCLE

/* 间距 */
#define UI_SPACE_XS         8
#define UI_SPACE_S          12
#define UI_SPACE_M          16
#define UI_SPACE_L          20
#define UI_SPACE_XL         24
#define UI_SPACE_XXL        32

/* 尺寸（交互下限 64，常用 88/130） */
#define UI_TOUCH_MIN        64
/* 全局列表项高度：以设置页为准，所有菜单/配置/列表项统一使用 */
#define UI_MENU_ROW_H       100
#define UI_ROW_GAP          12
/* vlist 的行距 = 项高 + 间距 */
#define UI_LIST_PITCH       (UI_MENU_ROW_H + UI_ROW_GAP)
#define UI_ROW_H            88
#define UI_TILE_W           200
#define UI_TILE_H           130
#define UI_APP_TILE_W       200
#define UI_APP_TILE_H       140
#define UI_SLIDER_H         64
#define UI_SWITCH_W         84
#define UI_SWITCH_H         48

/* 页面安全边距（圆角矩形全屏：左右 16，上 48 给状态区，下 24） */
#define UI_PAGE_PAD_X       16
#define UI_PAGE_PAD_TOP     48
#define UI_PAGE_PAD_BOTTOM  24
#define UI_SCREEN_W         460
#define UI_SCREEN_H         460

/* 初始化默认主题（暗色 + 强调色 + 正文字体）与共享样式。幂等。 */
void ui_theme_init(lv_display_t *disp);

lv_style_t *ui_style_screen(void);
lv_style_t *ui_style_card(void);
lv_style_t *ui_style_tile(void);
lv_style_t *ui_style_tile_pressed(void);
lv_style_t *ui_style_row(void);
lv_style_t *ui_style_text_primary(void);
lv_style_t *ui_style_text_secondary(void);

#ifdef __cplusplus
}
#endif
