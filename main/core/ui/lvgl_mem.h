/**
 * @file lvgl_mem.h
 * @brief LVGL 自定义分配器（core/ui/lvgl_mem.c）对外接口
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 分配计量（诊断）：内部/PSRAM 累计申请字节与笔数、内部最大单笔。
   累计值只增不减，看增量趋势；回答"LVGL 对象工作集多大、在哪" */
/* 是否优先把 LVGL 对象放内部 RAM（默认 true）。
 * 开机若需要恢复 WiFi/BT，应在 ui_init 前调 false：对象全放 PSRAM，
 * 保留内部 RAM 的连续块给协议栈；代价是 UI 遍历稍慢。 */
void lvgl_mem_set_internal_prefer(bool on);

void lvgl_mem_get_stats(size_t *int_bytes, size_t *psram_bytes,
                        uint32_t *int_cnt, uint32_t *psram_cnt,
                        size_t *int_max_alloc);

#ifdef __cplusplus
}
#endif