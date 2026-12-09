/**
 * @file uext_lcd.h
 * @brief 副屏视频输出：JPEG 硬解 → 居中裁剪 460×460 → 直写面板
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 准备解码引擎与 PSRAM 输出缓冲（每个副屏会话一次） */
esp_err_t uext_lcd_init(void);

/** 释放解码引擎与缓冲 */
void uext_lcd_deinit(void);

/**
 * @brief 解码并显示一帧 JPEG（阻塞到面板 DMA 完成）
 * @return true 显示成功
 */
bool uext_lcd_show_jpeg(const uint8_t *jpg, uint32_t len, uint16_t width,
                        uint16_t height);

#ifdef __cplusplus
}
#endif
