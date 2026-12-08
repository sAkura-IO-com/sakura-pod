/**
 * @file pod_fido.h
 * @brief Pico Keys / FIDO 密钥应用的统一接口（UI 只 include 这个）
 *
 * 后端是嵌入的 pico-keys-sdk + fido 组件（Picokeys 栈）。宿主固件通过
 * pod_fido_start() 启动；用户确认(UP)与状态显示由 UI 层通过本接口驱动。
 *
 * 线程模型：
 *  - pod_fido_start() 只需调用一次（建议首帧后、SD 初始化附近）。
 *  - pod_fido_confirm() / pod_fido_led_mode() 可从任意任务调用。
 *  - UP 全局提示由 core/ui/ui_fido_prompt 轮询 pod_fido_up_pending() 生成。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    POD_FIDO_LED_IDLE = 0,     /* 闲置 */
    POD_FIDO_LED_MOUNTED,      /* 就绪/已挂载 */
    POD_FIDO_LED_PROCESSING,   /* 处理中（等待用户确认等） */
    POD_FIDO_LED_SUSPENDED,    /* 挂起 */
} pod_fido_led_mode_t;

/** 启动密钥栈（幂等）。返回 0 成功。 */
int pod_fido_start(void);

/** 是否已启动。 */
bool pod_fido_is_started(void);

/**
 * 原地重启密钥栈（假死/挂起恢复用）。
 *
 * 强停卡工作线程、复位 HID/CCID/APDU/按键会话状态，然后软断开/重连 USB，
 * 让主机重新枚举并重新发送 CTAPHID_INIT（等同拔插一次）。一次性初始化
 * （PSA/分区 mmap/USB 驱动/core0 循环）保持不动，part0 里持久化的密钥不受影响。
 * 可从任意普通任务调用；未启动时返回 -1。
 */
int pod_fido_restart(void);

/** 是否有等待用户确认(UP)的请求。 */
bool pod_fido_up_pending(void);

/** 用户确认（触摸弹窗或 GPIO61 触发）。 */
void pod_fido_confirm(void);

/** 当前 LED/状态指示灯语义（用 LVGL 呈现）。 */
pod_fido_led_mode_t pod_fido_led_mode(void);

#ifdef __cplusplus
}
#endif
