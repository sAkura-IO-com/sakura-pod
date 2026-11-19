#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** CS43131 DAC 驱动（I2C 控制 + 复位，依据官方数据手册 DS1155 编写） */

/* 电源控制寄存器（0x020000）各电源域 PDN 位（置 1 = 掉电） */
#define CS43131_PWR_ASP    (1U << 6)
#define CS43131_PWR_HP     (1U << 4)
#define CS43131_PWR_XTAL   (1U << 3)

/** 初始化 CS43131（复位 → 晶振 → 直通 MCLK → ASP → HP → PCM 路径） */
esp_err_t cs43131_init(void);

/** 设置 ASP 采样率（仅写 0x01000B，不切换 MCLK） */
esp_err_t cs43131_set_sample_rate(uint32_t sample_rate);

/** 设置 PCM 数字音量（双通道） */
esp_err_t cs43131_set_volume(uint8_t vol);

/** 设置 PCM 静音 */
esp_err_t cs43131_set_mute(bool mute);

/** 获取当前配置的采样率 */
uint32_t cs43131_get_sample_rate(void);

/** 深度休眠前复位 CS43131（RESET# 拉低硬件复位，供 deepsleep 使用） */
esp_err_t cs43131_reset_for_sleep(void);

/** 把本设备句柄从 I2C 总线上摘除（供 deepsleep 前释放总线用） */
void cs43131_bus_detach(void);

#ifdef __cplusplus
}
#endif
