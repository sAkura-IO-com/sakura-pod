/**
 * @file ui_input.h
 * @brief 通用文本输入弹窗（LVGL 内置键盘，暗色样式）
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*ui_input_done_cb_t)(const char *text, bool accepted, void *ctx);

/**
 * 打开输入弹窗。text 只在回调期间有效（内部静态缓冲）。
 * @param password true = 显示为圆点
 */
void ui_input_open(const char *title, const char *initial, size_t max_len,
                   bool password, ui_input_done_cb_t cb, void *ctx);

void ui_input_close(void);
bool ui_input_is_open(void);

#ifdef __cplusplus
}
#endif
