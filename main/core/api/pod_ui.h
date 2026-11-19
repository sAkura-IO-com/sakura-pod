/**
 * @file pod_ui.h
 * @brief UI 统一接口（LVGL 任务上下文调用）
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

void pod_ui_toast(const char *text);
void pod_ui_toast_ms(const char *text, uint32_t ms);

/** 按 id 打开应用页（见 ui_app 注册表）。 */
bool pod_ui_open_app(const char *app_id);

/** 顶栏临时音量浮层（Phase 2 状态栏实现）。 */
void pod_ui_set_volume_overlay(bool show);

#ifdef __cplusplus
}
#endif
