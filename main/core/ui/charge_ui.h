#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 充电专用界面（插充电器开机 / 插着电关机后重启进入） */

/** 本次启动是否需要进入充电界面：
 *  PMU 判定为"纯插电开机"或 RTC 备份 RAM 里有充电界面请求。 */
bool charge_ui_boot_requested(void);

/** 进入充电界面：构建大环 UI、启动按键/拔电监控任务。
 *  调用返回后 app_main 应直接结束（充电模式不初始化音频/曲库/电源服务）。 */
void charge_ui_start(void);

/** 开机低电保护：电量 <=2% 且未插电时显示"电量过低，请充电"并等待 5 秒。
 *  期间插上充电器返回 true 且 *charger_plugged=true；
 *  始终没插电则写 PMU 关机并返回 true 且 *charger_plugged=false。
 *  电量正常/读数不可用/已插电时返回 false（不处理）。 */
bool charge_ui_low_battery_boot(bool *charger_plugged);

#ifdef __cplusplus
}
#endif
