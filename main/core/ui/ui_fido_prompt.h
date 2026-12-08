/**
 * @file ui_fido_prompt.h
 * @brief FIDO 用户确认(UP)的全局全屏提示
 *
 * 无论当前在哪个页面，只要密钥栈有等待用户确认的请求，就在顶层显示全屏
 * 确认框；若屏幕处于息屏状态，先唤醒屏幕再显示。确认期间暂时禁止自动息屏。
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** 启动 UP 轮询任务（需在 pod_fido_start() 之后、UI 首帧之后调用）。幂等。 */
void ui_fido_prompt_start(void);

#ifdef __cplusplus
}
#endif
