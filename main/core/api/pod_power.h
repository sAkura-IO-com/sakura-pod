/**
 * @file pod_power.h
 * @brief 电源/电池统一接口（AXP2101）
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t percent;      /* 0..100；0xFF = 未知 */
    uint16_t vbat_mv;
    bool charging;
    bool vbus;
    bool present;
} pod_battery_t;

/** 初始化（内部调用 battery_init，必须在触摸 I2C0 就绪后调用）。幂等。 */
esp_err_t pod_power_init(void);

/** 读取缓存快照（O(1)，不做 I2C）。返回 false 表示 PMU 不可用。 */
bool pod_power_battery(pod_battery_t *out);

/** 订阅电池更新（5s 一次，回调在电源任务上下文，勿做阻塞操作）。 */
void pod_power_subscribe(void (*cb)(const pod_battery_t *info, void *ctx),
                         void *ctx);

/** 软件关机（调用前请停止播放/写盘并 flush 配置）。 */
esp_err_t pod_power_off(void);

#ifdef __cplusplus
}
#endif
