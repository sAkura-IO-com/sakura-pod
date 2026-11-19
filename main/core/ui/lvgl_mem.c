/**
 * @file lvgl_mem.c
 * @brief LVGL 9 自定义内存分配器：内部 RAM 优先，吃紧时自动溢出 PSRAM
 *
 * 搬自上游 core/ui/lvgl_mem.c 的 CUSTOM 分配器框架，但内存策略按下游实际
 * 反转：上游因 WiFi/BT/上千控件把对象全放 PSRAM；下游 demo 对象树小、内部
 * RAM 空闲 300KB+，而实测对象在内部 RAM 的遍历/布局速度显著快于 PSRAM
 * （上游 S3 数据 21 vs 11fps），所以**优先内部 RAM**。
 *
 * 为什么不能只用 LVGL 内置堆：内置堆是固定大小静态数组（64KB 时图表页
 * lv_draw_add_task "Out of memory" 断言 → 看门狗复位；加大到 256KB 又会
 * 挤掉 /4 DMA 绘制缓冲的内部 RAM）。CUSTOM 模式按需分配、两池互补：
 *   · 小对象/样式：内部 RAM（快），直到空闲低于保留底线；
 *   · 图表页的大块临时图层/任务：自动溢出 PSRAM（16MB，不会 OOM）。
 *
 * 安全性：
 *   · 主绘制缓冲不走 lv_malloc（lvgl_port.c 用 heap_caps DMA 自管），不受影响；
 *   · 所有分配 64B 对齐（PPA 对图层缓冲的 cache line 要求）；
 *   · 溢出到 PSRAM 的临时图层被 lvgl_ppa_accel 的 esp_ptr_internal 检查
 *     自动回退 CPU 混合，不会误用 PPA；
 *   · free/realloc 用 IDF 堆函数，按指针实际所属堆区处理，两池指针可混用。
 */

#include "lvgl.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#if LV_USE_STDLIB_MALLOC == LV_STDLIB_CUSTOM

static const char *TAG = "lvgl_mem";

#define LVGL_MEM_INTERNAL  (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#define LVGL_MEM_PSRAM     (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define LVGL_MEM_ALIGN     64
/* 内部 RAM 保留底线：低于它小分配也不再往内部塞，给 WiFi/BT 波动留余量 */
#define LVGL_INTERNAL_RESERVE  (64 * 1024)
/* 尺寸分流阈值：≥2KB 的是图层/图像缓冲（单笔 24KB 级），直接去 PSRAM——
   它们量大、生命周期短，放内部会把 DMA 池碎片化（实测 dma largest=124B）；
   <2KB 的是对象/样式/draw dsc（滚动时 1 万+笔/秒的 churn），留内部快进快出，
   PSRAM 上每笔分配/释放的 cache 操作累积起来显著拖帧 */
#define LVGL_SMALL_ALLOC_MAX   2048
/* DMA 池护栏：WiFi 动态 RX 缓冲要从 DMA 池拿连续块。重渲染场景下小对象
   churn 会把 DMA 池切碎（实测 largest 31KB→124B）；最大连续块低于护栏时
   小分配也溢出 PSRAM，让 WiFi 的分配/释放把池子重新合并出大块。
   2026-11 实测：8KB 护栏下，字体预栅格化/SD 挂载后 largest 掉到 7.8KB，
   WiFi 起不来；提到 32KB 后预栅格化的缓存节点全部走 PSRAM，保留住
   BT 所需的 >21KB 连续块。 */
#define LVGL_DMA_POOL_GUARD    (32 * 1024)

static bool s_spill_logged = false;
static bool s_internal_prefer = true;

void lvgl_mem_set_internal_prefer(bool on)
{
    s_internal_prefer = on;
    ESP_LOGI(TAG, "internal prefer -> %d", (int)on);
}

/* 分配计量（诊断用）：内部/PSRAM 累计字节与笔数、内部最大单笔。
   由 net_infra 监视任务周期打印，回答"对象到底多大、该不该留内部" */
static size_t s_int_bytes = 0, s_psram_bytes = 0;
static uint32_t s_int_cnt = 0, s_psram_cnt = 0;
static size_t s_int_max_alloc = 0;

void lvgl_mem_get_stats(size_t *int_bytes, size_t *psram_bytes,
                        uint32_t *int_cnt, uint32_t *psram_cnt,
                        size_t *int_max_alloc)
{
    *int_bytes = s_int_bytes;
    *psram_bytes = s_psram_bytes;
    *int_cnt = s_int_cnt;
    *psram_cnt = s_psram_cnt;
    *int_max_alloc = s_int_max_alloc;
}

static void *lvgl_mem_alloc(size_t size)
{
    if (size == 0) {
        return NULL;
    }
    void *p = NULL;
    /* DMA 池最大块查询要遍历空闲链表，churn 高峰每笔都查太贵，5ms 缓存一次 */
    static int64_t s_dma_check_us;
    static size_t s_dma_largest;
    const int64_t now = esp_timer_get_time();
    if (now - s_dma_check_us > 5000) {
        s_dma_largest = heap_caps_get_largest_free_block(MALLOC_CAP_DMA);
        s_dma_check_us = now;
    }
    if (s_internal_prefer && size < LVGL_SMALL_ALLOC_MAX &&
        s_dma_largest >= LVGL_DMA_POOL_GUARD &&
        heap_caps_get_free_size(LVGL_MEM_INTERNAL) >= LVGL_INTERNAL_RESERVE + size) {
        p = heap_caps_aligned_alloc(LVGL_MEM_ALIGN, size, LVGL_MEM_INTERNAL);
        if (p != NULL) {
            s_int_bytes += size;
            s_int_cnt++;
            if (size > s_int_max_alloc) {
                s_int_max_alloc = size;
            }
            return p;
        }
    }
    p = heap_caps_aligned_alloc(LVGL_MEM_ALIGN, size, LVGL_MEM_PSRAM);
    if (p != NULL) {
        s_psram_bytes += size;
        s_psram_cnt++;
        /* 只有小对象被压力/护栏挤出去才算"吃紧"；≥2KB 图层本来就走 PSRAM */
        if (!s_spill_logged && size < LVGL_SMALL_ALLOC_MAX) {
            s_spill_logged = true;
            ESP_LOGI(TAG, "内部 RAM 吃紧，LVGL 小分配溢出到 PSRAM（正常现象）");
        }
    }
    return p;
}

void lv_mem_init(void)
{
}

void lv_mem_deinit(void)
{
}

void *lv_malloc_core(size_t size)
{
    return lvgl_mem_alloc(size);
}

void lv_free_core(void *p)
{
    heap_caps_free(p);
}

void *lv_realloc_core(void *p, size_t new_size)
{
    if (p == NULL) {
        return lvgl_mem_alloc(new_size);
    }
    if (new_size == 0) {
        heap_caps_free(p);
        return NULL;
    }
    /* heap_caps_realloc 不保证 64B 对齐，用 alloc+copy+free 代替；
       新分配失败时原指针保持有效（符合 lv_realloc 约定） */
    void *np = lvgl_mem_alloc(new_size);
    if (np == NULL) {
        return NULL;
    }
    const size_t old_size = heap_caps_get_allocated_size(p);
    memcpy(np, p, old_size < new_size ? old_size : new_size);
    heap_caps_free(p);
    return np;
}

void lv_mem_monitor_core(lv_mem_monitor_t *mon_p)
{
    multi_heap_info_t info;
    heap_caps_get_info(&info, LVGL_MEM_PSRAM);
    const size_t total = info.total_free_bytes + info.total_allocated_bytes;
    mon_p->total_size = total;
    mon_p->free_cnt = info.free_blocks;
    mon_p->free_size = info.total_free_bytes;
    mon_p->free_biggest_size = info.largest_free_block;
    mon_p->used_cnt = info.allocated_blocks;
    mon_p->max_used = info.total_allocated_bytes;
    mon_p->used_pct = (total > 0) ? (uint8_t)((info.total_allocated_bytes * 100) / total) : 0;
    mon_p->frag_pct = (info.total_free_bytes > 0)
        ? (uint8_t)(100 - (info.largest_free_block * 100) / info.total_free_bytes) : 0;
}

lv_result_t lv_mem_test_core(void)
{
    void *p = lvgl_mem_alloc(1);
    if (p == NULL) {
        return LV_RESULT_INVALID;
    }
    heap_caps_free(p);
    return LV_RESULT_OK;
}

#endif /* LV_USE_STDLIB_MALLOC == LV_STDLIB_CUSTOM */