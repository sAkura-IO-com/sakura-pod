/**
 * @file mem_log.c
 * @brief 启动分段内存埋点
 *
 * 只读查询 heap_caps 与 lvgl_mem 的累计计数，打一条可解析的 INFO 日志：
 *   [mem] t=123ms mark=app_main int=207900/110000 dma=53500/31000 psram=15600000
 *         | d_int=0 d_ilg=0 d_dma=0 d_dlg=0 d_psram=0
 *         | lvgl_int=0B/0 psram=0B/0 max=0B
 *
 * 差值口径：d_xxx = 上一阶段余量 - 本阶段余量（正数=这一阶段用掉了多少；
 * 负数=这一阶段反而还回来了，例如关闭无线栈）。PSRAM 在 boot 阶段通常是 0。
 */
#include "core/diag/mem_log.h"

#include "core/ui/lvgl_mem.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "mem_log";

typedef struct {
    size_t int_free;
    size_t int_largest;
    size_t dma_free;
    size_t dma_largest;
    size_t psram_free;
} mem_snapshot_t;

static int64_t s_t0_us = 0;
static bool s_have_prev = false;
static mem_snapshot_t s_prev;
static esp_timer_handle_t s_steady_timer = NULL;

static void mem_log_snapshot(mem_snapshot_t *out)
{
    out->int_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    out->int_largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    out->dma_free = heap_caps_get_free_size(MALLOC_CAP_DMA);
    out->dma_largest = heap_caps_get_largest_free_block(MALLOC_CAP_DMA);
    out->psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
}

static int32_t mem_log_delta(size_t prev, size_t cur)
{
    return (int32_t)(prev - cur);
}

static void mem_log_print(const char *phase)
{
    mem_snapshot_t cur;
    mem_log_snapshot(&cur);

    size_t lvgl_int = 0;
    size_t lvgl_psram = 0;
    size_t lvgl_int_max = 0;
    uint32_t lvgl_int_cnt = 0;
    uint32_t lvgl_psram_cnt = 0;
    lvgl_mem_get_stats(&lvgl_int, &lvgl_psram, &lvgl_int_cnt, &lvgl_psram_cnt,
                       &lvgl_int_max);

    const uint32_t t_ms = (uint32_t)((esp_timer_get_time() - s_t0_us) / 1000);
    const int32_t d_int = s_have_prev ? mem_log_delta(s_prev.int_free, cur.int_free) : 0;
    const int32_t d_ilg = s_have_prev ? mem_log_delta(s_prev.int_largest, cur.int_largest) : 0;
    const int32_t d_dma = s_have_prev ? mem_log_delta(s_prev.dma_free, cur.dma_free) : 0;
    const int32_t d_dlg = s_have_prev ? mem_log_delta(s_prev.dma_largest, cur.dma_largest) : 0;
    const int32_t d_psram = s_have_prev ? mem_log_delta(s_prev.psram_free, cur.psram_free) : 0;

    ESP_LOGI(TAG,
             "[mem] t=%ums mark=%s int=%u/%u dma=%u/%u psram=%u | "
             "d_int=%d d_ilg=%d d_dma=%d d_dlg=%d d_psram=%d | "
             "lvgl_int=%uB/%u psram=%uB/%u max=%uB",
             (unsigned)t_ms, phase,
             (unsigned)cur.int_free, (unsigned)cur.int_largest,
             (unsigned)cur.dma_free, (unsigned)cur.dma_largest,
             (unsigned)cur.psram_free,
             (int)d_int, (int)d_ilg, (int)d_dma, (int)d_dlg, (int)d_psram,
             (unsigned)lvgl_int, (unsigned)lvgl_int_cnt,
             (unsigned)lvgl_psram, (unsigned)lvgl_psram_cnt,
             (unsigned)lvgl_int_max);

    s_prev = cur;
    s_have_prev = true;
}

static void mem_log_steady_cb(void *arg)
{
    (void)arg;
    mem_log_mark("idle_10s");
}

void mem_log_init(void)
{
    if (s_t0_us != 0) {
        return;
    }

    esp_log_level_set(TAG, ESP_LOG_INFO);
    s_t0_us = esp_timer_get_time();
    s_have_prev = false;
    mem_log_print("boot");

    /* 一次性稳态采样：启动 10s 后（首帧/触摸/无线都已就绪）再打一条 */
    const esp_timer_create_args_t args = {
        .callback = mem_log_steady_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "mem_steady",
        .skip_unhandled_events = true,
    };
    if (esp_timer_create(&args, &s_steady_timer) == ESP_OK) {
        esp_timer_start_once(s_steady_timer, 10 * 1000 * 1000);
    } else {
        ESP_LOGW(TAG, "steady timer create failed, idle_10s mark skipped");
    }
}

void mem_log_mark(const char *phase)
{
    if (s_t0_us == 0) {
        mem_log_init();
    }
    mem_log_print(phase);
}
