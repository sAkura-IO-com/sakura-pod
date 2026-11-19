#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** JPEG 封面解码（ESP32-S31 硬件 JPEG 解码器 → 失败退回 esp_jpeg/tjpgd） */

/** 解码 JPEG 数据为 LVGL RGB565 图片 */
esp_err_t cover_jpeg_decode(const uint8_t *jpeg, uint32_t len, lv_image_dsc_t *out);

/** 释放 cover_jpeg_decode 分配的图片（安全；img 可为 NULL 或全零） */
void cover_jpeg_free(lv_image_dsc_t *img);

#ifdef __cplusplus
}
#endif
