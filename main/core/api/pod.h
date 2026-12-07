/**
 * @file pod.h
 * @brief SakuraPod 统一应用接口（应用只 include 这一个头文件）
 *
 * 线程模型：
 *  - pod_power/pod_time/pod_fs 的 getter 只读缓存或做短 I/O，任意任务可调用；
 *  - pod_audio_* 可从任意任务调用（内部串行化）；
 *  - pod_ui_* 必须与 LVGL 同线程（持 lvgl_port_lock）。
 *
 * 内存约定：getter 不分配内存；需要缓冲区的接口由调用方提供。
 */
#pragma once

#include "core/api/pod_audio.h"
#include "core/api/pod_config.h"
#include "core/api/pod_fido.h"
#include "core/api/pod_fs.h"
#include "core/api/pod_power.h"
#include "core/api/pod_time.h"
#include "core/api/pod_ui.h"
