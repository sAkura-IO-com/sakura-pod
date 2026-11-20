#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 电源服务（息屏/亮屏管理 + 自动关机策略 + 低电保护） */

/** 初始化电源服务：固定 CPU 频率 320MHz、订阅触摸活动、启动 */
void power_service_init(void);
void power_service_set_audio_active(bool active);

/** 息屏后保留音频负载所需频率，空闲时降到 80MHz。 */
void power_service_screen_off(void);

/** 亮屏（恢复亮度 + 恢复 LVGL + CPU 恢复 320MHz）。未息屏时直接返回 */
void power_service_screen_on(void);

/** @brief 息屏/亮屏切换（双键同时按下调用） */
void power_service_screen_toggle(void);

/** @brief 当前是否处于息屏状态 */
bool power_service_is_screen_off(void);

/** 记录一次用户活动（按键/触摸），刷新自动息屏的计时基准 */
void power_service_note_activity(void);

/** 距最近一次用户活动的空闲秒数（无操作已持续多久） */
uint32_t power_service_get_idle_sec(void);

/** 暂时禁止"无操作自动息屏"（按住唤醒），用于网络对时等长流程 */
void power_service_set_hold_awake(bool hold);

#ifdef __cplusplus
}
#endif
