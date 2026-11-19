/**
 * @file ui_shell.h
 * @brief 主屏壳：首页 pager + 覆盖式控制中心/应用列表
 *
 * 所有横向/纵向手势由 ui_gesture 统一仲裁；壳只负责创建对象与绑定触发区。
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

void ui_shell_create(lv_obj_t *screen);

lv_obj_t *ui_shell_home_pager(void);

void ui_shell_goto_control_center(void);
void ui_shell_goto_home(void);
void ui_shell_goto_app_list(void);

/* 把额外对象（如顶部状态栏、底部触发条）绑定为抽屉打开触发区。 */
void ui_shell_bind_control_center_trigger(lv_obj_t *obj);
void ui_shell_bind_app_list_trigger(lv_obj_t *obj);

#ifdef __cplusplus
}
#endif
