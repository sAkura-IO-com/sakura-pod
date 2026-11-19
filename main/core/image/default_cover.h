#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 默认封面图引用（仿 system_font.h 的开关切换模式） */

/** 2bit 索引色版默认封面（始终编译，省空间调试用） */
extern const lv_image_dsc_t default_cover;

#ifdef CONFIG_UI_COVER_FLASH
/** RGB565 真彩色版默认封面（极速，条件编译） */
extern const lv_image_dsc_t default_cover_flash;
#endif

#ifdef CONFIG_UI_COVER_FLASH
#define DEFAULT_COVER_IMG (&default_cover_flash)
#else
#define DEFAULT_COVER_IMG (&default_cover)
#endif

#ifdef __cplusplus
}
#endif
