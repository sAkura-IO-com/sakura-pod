/**
 * @file uext_frame.h
 * @brief 副屏 USB 视频帧池（空帧 / 满帧双队列，全部在 PSRAM）
 *
 * 移植自 xkk6663/uext_screen 的 usb_frame.c：USB 收帧任务从空帧队列取缓冲，
 * 收满一帧后投到满帧队列；解码任务取满帧、用完归还。帧数据不放内部 RAM。
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t width;
    uint16_t height;
    uint32_t received;
    uint32_t total;
} uext_frame_info_t;

typedef struct {
    size_t cap;           /* data 容量 */
    uint8_t *data;        /* PSRAM 帧缓冲 */
    uext_frame_info_t info;
} uext_frame_t;

/** 创建帧池（count 个 cap 字节的 PSRAM 缓冲） */
esp_err_t uext_frames_init(int count, size_t cap);

/** 销毁帧池（必须先停掉 USB 收帧） */
void uext_frames_deinit(void);

/** 取一个空帧，没有则返回 NULL */
uext_frame_t *uext_frame_get_empty(void);

/** 等一个满帧（timeout_ms=0 表示不等待），超时返回 NULL */
uext_frame_t *uext_frame_get_filled(uint32_t timeout_ms);

/** 归还空帧 */
esp_err_t uext_frame_return_empty(uext_frame_t *frame);

/** 提交满帧 */
esp_err_t uext_frame_send_filled(uext_frame_t *frame);

#ifdef __cplusplus
}
#endif
