#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** 应用层按键分发（S31 双键，恢复 S3 时代的映射） */

/** 初始化按键分发：注册 button_service 事件回调与上键长按阈值提供者 */
void key_handler_init(void);

#ifdef __cplusplus
}
#endif
