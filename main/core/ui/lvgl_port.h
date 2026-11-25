#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief SPI DMA 传输完成中断回调（供 display.c 注册到 on_color_trans_done）
 */
bool lvgl_port_notify_flush_ready(esp_lcd_panel_io_handle_t panel_io,
                                  esp_lcd_panel_io_event_data_t *edata,
                                  void *user_ctx);

/**
 * @brief 获取传递给 on_color_trans_done 的上下文指针
 */
void *lvgl_port_get_flush_ctx(void);

/**
 * @brief 初始化 LVGL 核心、显示驱动、片上 DMA 双缓冲及 2ms 心跳定时器
 * @note  须在 display_init() 之前调用（确保 lvgl_port_get_flush_ctx() 返回有效指针），
 *        或在 display_init() 之后通过 lvgl_port_bind_panel() 绑定面板句柄。
 */
void lvgl_port_init(void);

/**
 * @brief 绑定 display_init() 返回的面板句柄并启动 LVGL 渲染任务
 */
void lvgl_port_start(esp_lcd_panel_handle_t panel_handle);

/**
 * @brief 获取 LVGL 互斥锁（调用任何 lv_* API 或在刷屏期间发送 SPI 亮度命令前必须加锁）
 * @param timeout_ms 超时时间（毫秒），传 0 表示无限等待
 * @return true 加锁成功，false 超时
 */
bool lvgl_port_lock(uint32_t timeout_ms);

/**
 * @brief 释放 LVGL 互斥锁
 */
void lvgl_port_unlock(void);

/**
 * @brief 设置触摸句柄（异步初始化完成后调用；就绪前读回调返回未按下）
 */
void lvgl_port_set_touch_handle(esp_lcd_touch_handle_t tp);

/** 触摸事件回调（LVGL 任务上下文，已持锁）：按下/坐标变化时通知 */
typedef void (*lvgl_port_touch_cb_t)(bool pressed, uint16_t x, uint16_t y,
                                     void *user_ctx);

/** 注册触摸事件回调（复用 LVGL 输入设备的轮询，不额外占定时器） */
void lvgl_port_register_touch_cb(lvgl_port_touch_cb_t cb, void *user_ctx);

/** 注销触摸事件回调（cb + user_ctx 精确匹配） */
void lvgl_port_unregister_touch_cb(lvgl_port_touch_cb_t cb, void *user_ctx);

/** 挂起 LVGL：冻结 LVGL 时间 + 挂起渲染/触摸任务（息屏用） */
void lvgl_port_suspend(void);

/** 恢复 LVGL：解冻时间轴 + 恢复任务 */
void lvgl_port_resume(void);

/* LVGL 任务当前是否确实处于挂起状态（suspend 因忙被拒绝时返回 false） */
bool lvgl_port_is_suspended(void);

#ifdef __cplusplus
}
#endif