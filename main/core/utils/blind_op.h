#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** 盲操模式：息屏下独立触摸轮询 + 手势控制播放（不经过 LVGL、不亮屏）。
 *  由 power_service 在息屏/亮屏重活中按 config_store_get_blind_op() 调用 */

/** 启动盲操手势任务（幂等；息屏重活上下文调用） */
void blind_op_start(void);

/** 停止盲操手势任务（幂等；等待手指释放握手，防亮屏幽灵点击） */
void blind_op_stop(void);

#ifdef __cplusplus
}
#endif