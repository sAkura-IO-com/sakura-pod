#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_sleep.h"
#include "esp_system.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 开机原因：主控（ESP32-S31）复位/唤醒原因 + AXP2101 本次开机来源
 *  ⚠ 必须在 battery_init（AXP2101 初始化）之后调用 */

/** PMU（0x20）本次开机的触发来源（优先按键/VBUS，取最主要的那个） */
typedef enum {
    BOOT_POWER_SRC_UNKNOWN = 0,   /* PMU 不可用 / 没有可识别来源 */
    BOOT_POWER_SRC_KEY,           /* 按住 PWRON 超过 ONLEVEL */
    BOOT_POWER_SRC_VBUS,          /* 插入 VBUS（充电器） */
    BOOT_POWER_SRC_BATTERY,       /* 电池插入且电压正常 */
    BOOT_POWER_SRC_IRQ,           /* IRQ 脚拉低 */
    BOOT_POWER_SRC_EN,            /* EN 模式（PWRON 恒高） */
    BOOT_POWER_SRC_OTHER,         /* 其它/未定义组合 */
} boot_power_source_t;

/** 一次开机原因的完整快照（boot_reason_init 时采样一次，之后只读） */
typedef struct {
    esp_reset_reason_t       reset_reason;   /* 主控复位原因 */
    esp_sleep_wakeup_cause_t wakeup_cause;   /* 深度睡眠唤醒原因（本项目恒 UNDEFINED） */
    uint32_t                 wakeup_causes;  /* 唤醒来源位图（esp_sleep_get_wakeup_causes） */
    bool     pmu_available;                  /* AXP2101 是否可读 */
    uint8_t  pwron_status;                   /* 0x20 原始值 */
    uint8_t  pwr_off_status;                 /* 0x21 上次关机原因原始值 */
    bool     pmu_key;                        /* 0x20[0] PWRON 按键开机 */
    bool     pmu_vbus;                       /* 0x20[2] VBUS 插入开机 */
    bool     pmu_battery;                    /* 0x20[4] 电池插入开机 */
    bool     pmu_irq;                        /* 0x20[1] IRQ 脚拉低开机 */
    bool     pmu_en;                         /* 0x20[5] EN 模式 */
    boot_power_source_t source;              /* 归并后的主要开机来源 */
} boot_reason_t;

/** 采样并打印本次开机原因（在 battery_init 之后调用一次） */
void boot_reason_init(void);

/** @brief 取开机原因快照（boot_reason_init 之前调用返回全 0/UNKNOWN） */
const boot_reason_t *boot_reason_get(void);

/** 本次是否属于"插充电器开机"（应进入充电专用界面） */
bool boot_reason_is_charger_boot(void);

/** 请求下一次启动进入充电专用界面（写 PCF85063A 备份 RAM，软复位不掉） */
esp_err_t boot_reason_request_charge_ui(void);

/** 本次启动是否被请求进入充电专用界面（"插着电关机"路径） */
bool boot_reason_charge_ui_requested(void);

/** 消费/清除充电界面启动请求 */
void boot_reason_clear_charge_ui_request(void);

/** @brief 复位原因的可读名字（日志用；未知返回 "OTHER"） */
const char *boot_reason_reset_name(esp_reset_reason_t reason);

/** @brief 唤醒原因的可读名字（日志用；未知返回 "OTHER"） */
const char *boot_reason_wakeup_name(esp_sleep_wakeup_cause_t cause);

/** @brief 开机来源的可读名字（日志用） */
const char *boot_reason_source_name(boot_power_source_t source);

#ifdef __cplusplus
}
#endif
