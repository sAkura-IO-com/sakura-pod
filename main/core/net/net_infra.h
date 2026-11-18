/**
 * @file net_infra.h
 * @brief WiFi/BT 基础设施（无 UI，状态走日志，首页开关控制）
 *
 * net_infra_init() 只建基础设施（NVS/netif/事件/控制与监视任务），
 * WiFi/BT 默认关闭，由 net_infra_wifi_set()/net_infra_bt_set() 按需
 * 初始化/释放——关闭时真正回收内部 RAM，供 LVGL 与将来 app 使用。
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* NVS + netif + 事件循环 + 控制任务 + 内存/无线状态监视任务。
 * WiFi/BT 默认关闭。失败只打日志不阻断开机（UI 仍可用）。 */
void net_infra_init(void);

/* 开关 WiFi/BT（异步执行，立即返回；结果见 net_infra 日志）。
 * 重复设置同状态无副作用。WiFi 开启后自动连接/断线重连。 */
void net_infra_wifi_set(bool on);
void net_infra_bt_set(bool on);

#ifdef __cplusplus
}
#endif