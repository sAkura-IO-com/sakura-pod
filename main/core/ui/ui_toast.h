/**
 * @file ui_toast.h
 * @brief 全局轻提示（底部胶囊 + 倒计时环，2s 自动消失）
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void ui_toast_show(const char *text);
void ui_toast_show_ms(const char *text, uint32_t duration_ms);
bool ui_toast_is_shown(void);

#ifdef __cplusplus
}
#endif
