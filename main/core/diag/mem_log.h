/**
 * @file mem_log.h
 * @brief 启动分段内存埋点（只读 heap/LVGL 计数，输出单行结构化日志）
 *
 * 用法：app_main 起点调用 mem_log_init()，各阶段调用 mem_log_mark("名字")。
 * 输出格式固定，由 tools/mem_report.py 解析成"阶段 / 绝对余量 / 相对上一阶段差值"表。
 * 不参与调度、不分配内存，可安全在任务上下文调用。
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* 记录基线并打 mark=boot；同时安排 10s 后的一次性稳态采样（idle_10s）。 */
void mem_log_init(void);

/* 打一个阶段点：内部/DMA/PSRAM 余量与最大连续块、相对上一阶段的差值、
   LVGL 分配累计值。首次调用会自动初始化。 */
void mem_log_mark(const char *phase);

#ifdef __cplusplus
}
#endif
