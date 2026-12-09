/**
 * @file uext_usb.h
 * @brief 副屏 USB 设备端（Vendor Bulk 收 JPEG 帧）
 *
 * 移植自 xkk6663/uext_screen（Espressif usb_extend_screen 示例）：
 *  - 设备伪装成 VID 0x303A / PID 0x2987 的单功能 USB 显示器；
 *  - Product 字符串里报告分辨率 / 编码 / 帧率 / 单帧上限，Windows 端
 *    xfz1986 IDD 驱动据此自动匹配模式（格式见 xfz 驱动 README）；
 *  - 只保留 Vendor Bulk OUT 一条数据通路（视频），不带触摸 HID / UAC。
 *
 * 与 Pico Keys/FIDO 的共存：本机 USB OTG 控制器只有一套，FIDO 栈开机就
 * 占用了它。进入副屏时先 tinyusb_driver_uninstall() 卸掉 FIDO 栈，装上
 * 我们自己的设备描述符；退出时卸掉我们的、把 FIDO 的 tinyusb_config_t
 * 原样装回去（Windows 会重新枚举 FIDO）。两套栈不会同时存在。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "core/hardware/uext/uext_frame.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 面板 460x460，但驱动只支持固定档位：480x480 在支持列表里，
   解码后居中裁掉上下左右各 10px 正好铺满 460x460 可见区。 */
#define UEXT_STREAM_W        480
#define UEXT_STREAM_H        480
#define UEXT_PANEL_VISIBLE_W 460
#define UEXT_PANEL_VISIBLE_H 460
#define UEXT_FRAME_LIMIT_B   (128 * 1024)
#define UEXT_FRAME_COUNT     4

/** 启动 USB 设备（接管 FIDO）+ 创建帧池 */
esp_err_t uext_usb_start(void);

/** 停止 USB 设备并释放帧池，恢复 FIDO 的 USB 栈 */
void uext_usb_stop(void);

/** 取一个收满的帧（timeout_ms=0 不等待）；用完必须 release */
uext_frame_t *uext_usb_take_frame(uint32_t timeout_ms);

/** 归还帧缓冲 */
void uext_usb_release_frame(uext_frame_t *frame);

/** USB 是否已挂载到主机（枚举完成） */
bool uext_usb_mounted(void);

#ifdef __cplusplus
}
#endif
