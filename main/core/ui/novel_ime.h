/**
 * @file novel_ime.h
 * @brief 小说 App 拼音输入法封装（基于 lvgl_pinyin_ime，适配 460x460）
 *
 * 以全屏浮层形式在 lv_layer_top 上显示：标题 + 输入框 + 26 键拼音键盘。
 * 必须在 LVGL 任务（持锁）上下文调用。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*novel_ime_done_cb_t)(const char *text, bool accepted, void *ctx);

/** 打开输入浮层。text 仅在回调期间有效。 */
void novel_ime_open(const char *title, const char *initial, size_t max_len,
                    novel_ime_done_cb_t cb, void *ctx);

void novel_ime_close(void);
bool novel_ime_is_open(void);

#ifdef __cplusplus
}
#endif
