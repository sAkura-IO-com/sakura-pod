#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 睡眠定时器（独立后台任务倒计时，到点触发伪关机）
 *  注意：定时到点进入 deepsleep 后系统重启 */

/** 初始化睡眠定时器（创建倒计时任务，可重复调用） */
void sleep_timer_init(void);

/** 开机默认应自动开启的睡眠定时分钟数（纯查询，无副作用） */
uint32_t sleep_timer_boot_autostart_min(void);

/** 设置/取消睡眠定时 */
void sleep_timer_set(uint32_t minutes);

/** @brief 当前定时分钟数（0 = 未定时）。返回设置值，不含已流逝部分 */
uint32_t sleep_timer_get_minutes(void);

/** 当前剩余时间（秒），供 UI 显示"分:秒" */
uint32_t sleep_timer_get_remaining_s(void);

/** @brief 是否已开启睡眠定时 */
bool sleep_timer_is_active(void);

/** @brief 是否正在音量渐降（睡眠定时最后 30 秒） */
bool sleep_timer_fade_is_active(void);

/** 静默取消音量渐降（不恢复音量） */
void sleep_timer_fade_cancel(void);

/** 清醒感知：用户动作（切歌/播放控制/点歌等）触发睡眠定时加时 */
void sleep_timer_note_activity(void);

/** 释放睡眠定时任务（仅"重新扫描/重启前腾内部 RAM"场景使用） */
void sleep_timer_release_task(void);

#ifdef __cplusplus
}
#endif
