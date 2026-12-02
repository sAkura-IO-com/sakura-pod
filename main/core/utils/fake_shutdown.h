#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** 关机流程（S31：AXP2101 软关机，替代 S3 的 deepsleep 伪关机） */

/** 普通关机（睡眠定时器/低电等自动策略调用） */
void fake_shutdown_enter(void);

/** 电源键长按关机（PMU 按键事件调用；保留兼容，等同 user_off） */
void fake_shutdown_wait_power_off(void);

/** 用户意图关机（上键长按 / 睡眠定时）：插电则重启进充电界面，否则 PMU 断电 */
void fake_shutdown_user_off(void);

/** 充电专用界面里"拔掉充电器"触发的关机 */
void fake_shutdown_charger_unplugged(void);

#ifdef __cplusplus
}
#endif
