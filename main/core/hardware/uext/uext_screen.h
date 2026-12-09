/**
 * @file uext_screen.h
 * @brief 副屏 App 会话（USB 视频独占面板）
 *
 * 职责划分：
 *  - 本模块只管"收帧 → 解码 → 直写面板"和会话状态，不碰 LVGL；
 *  - 调用方（UI 页面里创建的会话任务）负责在 run() 之前挂起 LVGL、
 *    暂停音乐、禁止自动息屏，并在 run() 返回后恢复；
 *  - 上键退出：key_handler 看到 is_active() 就调用 request_stop()。
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 副屏会话是否进行中（上键据此改为"退出副屏"） */
bool uext_screen_is_active(void);

/** 请求退出（按键任务/任意任务可调用，异步生效） */
void uext_screen_request_stop(void);

/**
 * @brief 运行副屏会话（阻塞直到 request_stop）
 *
 * 前置条件：LVGL 已挂起（否则会与 LVGL 刷屏抢 QSPI 总线）。
 * 内部完成：接管 FIDO 的 USB → 收 JPEG → 解码 → 直写面板 → 退出时恢复 FIDO USB。
 */
esp_err_t uext_screen_run(void);

#ifdef __cplusplus
}
#endif
