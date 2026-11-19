/**
 * @file net_infra.h
 * @brief WiFi/BT 基础设施 + 连接页所需的状态/扫描接口
 *
 * WiFi/BT 默认关闭，按需初始化/释放（关闭时真正回收内部 RAM）。
 * 连接状态与扫描结果由 UI 轮询；协议栈回调只更新缓存。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* 自动化测试开关：置 1 后进入 WiFi/蓝牙页面会自动开启对应无线并开始扫描。
 * 默认 0（关闭），正式固件保持关闭。 */
#ifndef NET_AUTO_ENABLE_ON_PAGE
#define NET_AUTO_ENABLE_ON_PAGE 0
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool wifi_on;          /* 用户意图 */
    bool wifi_active;      /* 协议栈已启动 */
    bool wifi_connected;
    bool wifi_scanning;
    char ssid[33];
    char ip[16];
    int8_t rssi;
    bool bt_on;
    bool bt_active;
    bool bt_scanning;
    bool bt_discoverable;
    char bt_name[33];
    char bt_mac[18];
} net_status_t;

typedef struct {
    char ssid[33];
    int8_t rssi;
    bool secure;
} net_wifi_ap_t;

typedef struct {
    uint8_t bda[6];
    char name[64];
    int8_t rssi;
    bool bonded;
} net_bt_device_t;

/* NVS + netif + 事件循环 + 控制任务 + 监视任务。 */
void net_infra_init(void);

/* 开关（异步，立即返回；会写入 NVS 记忆）。WiFi/BT 硬件互斥。 */
void net_infra_wifi_set(bool on);
void net_infra_bt_set(bool on);

/* 开机恢复上次的无线开关状态（在 UI 首帧后调用）。 */
void net_infra_restore_saved(void);

void net_infra_get_status(net_status_t *out);

/* ---------------- WiFi ---------------- */

/** 保存账号密码并重启 WiFi（异步）。 */
void net_infra_wifi_configure(const char *ssid, const char *password);

/** 扫描周边 AP（需要 WiFi 已启动）；结果由 *_scan_get 读取。 */
void net_infra_wifi_scan_start(void);
void net_infra_wifi_scan_stop(void);
int net_infra_wifi_scan_count(void);
bool net_infra_wifi_scan_get(int idx, net_wifi_ap_t *out);

/* ---------------- 蓝牙（Classic BR/EDR） ---------------- */

void net_infra_bt_set_name(const char *name);
void net_infra_bt_set_discoverable(bool on);

void net_infra_bt_scan_start(void);
void net_infra_bt_scan_stop(void);
int net_infra_bt_scan_count(void);
bool net_infra_bt_scan_get(int idx, net_bt_device_t *out);

int net_infra_bt_bond_count(void);
bool net_infra_bt_bond_get(int idx, net_bt_device_t *out);
void net_infra_bt_forget(const uint8_t bda[6]);

#ifdef __cplusplus
}
#endif
