#include "core/ui/lvgl_port.h"
#include "core/diag/mem_log.h"
#include "core/ui/lvgl_ppa_accel.h"
#include "core/hardware/display.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "lvgl_port";

static lv_display_t *s_disp = NULL;
static esp_lcd_panel_handle_t s_panel_handle = NULL;
static SemaphoreHandle_t s_lvgl_mux = NULL;
static TaskHandle_t s_lvgl_task = NULL;
static volatile bool s_suspended = false;
/* 触摸句柄：异步初始化，就绪前为 NULL */
static esp_lcd_touch_handle_t s_touch_handle = NULL;

/* LVGL 时间冻结（息屏挂起）：挂起期间 tick 停在挂起点，恢复后从挂起点继续 */
static volatile int64_t s_tick_pause_start_us = -1;
static volatile int64_t s_tick_paused_total_us = 0;

/* 触摸校准：以屏幕中心为锚收缩，30/30 即关闭 */
#define TOUCH_CAL_NUM  29
#define TOUCH_CAL_DEN  30
#define TOUCH_CAL_CX   (EXAMPLE_LCD_H_RES / 2)
#define TOUCH_CAL_CY   (EXAMPLE_LCD_V_RES / 2)

static uint16_t s_last_touch_x = 0;
static uint16_t s_last_touch_y = 0;

/* 刷新帧计数（搬上游 s_refr_cnt 模式）：每真正绘制一次加一。
   ⚠ 不能数 LV_EVENT_REFR_READY：那个事件每个刷新定时器周期都发，静止时
   也会给出 ~62fps 的假值。LV_EVENT_RENDER_START 只在有无效区域、真正
   进入绘制时触发，静止时为 0。LVGL 任务里每 2s 换算成 fps 打日志。 */
static volatile uint32_t s_refr_cnt = 0;
static volatile int64_t s_last_render_us = 0;
static volatile uint32_t s_min_delta_us = 0xFFFFFFFFu;

/* 临时性能计数：定位 CPU 绘制 vs DMA 提交 */
static volatile uint32_t s_handler_us_sum = 0;
static volatile uint32_t s_handler_us_max = 0;
static volatile uint32_t s_handler_cnt = 0;
static volatile uint32_t s_flush_us_sum = 0;
static volatile uint32_t s_flush_us_max = 0;
static volatile uint32_t s_flush_cnt = 0;

static void lvgl_render_event_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_RENDER_START) {
        return;
    }
    s_refr_cnt++;
    const int64_t now = esp_timer_get_time();
    const int64_t last = s_last_render_us;
    if (last != 0 && now > last) {
        const uint32_t delta = (uint32_t)(now - last);
        /* >1ms 过滤同一帧内多个无效区域的连续 RENDER_START */
        if (delta > 1000 && delta < s_min_delta_us) {
            s_min_delta_us = delta;
        }
    }
    s_last_render_us = now;
}

/* 触摸事件订阅（多订阅者）：由 indev 轮询统一驱动 */
#define TOUCH_CB_MAX 4
typedef struct {
    lvgl_port_touch_cb_t cb;
    void *ctx;
} touch_cb_entry_t;
static touch_cb_entry_t s_touch_cbs[TOUCH_CB_MAX];
static uint8_t s_touch_cb_count = 0;

/* 触摸读回调：把 CST820 坐标交给 LVGL */
static void lvgl_touchpad_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;

    data->state = LV_INDEV_STATE_RELEASED;
    data->point.x = s_last_touch_x;
    data->point.y = s_last_touch_y;
    if (s_touch_handle == NULL) {
        return;
    }

    uint16_t touchpad_x = 0, touchpad_y = 0;
    uint8_t touchpad_cnt = 0;
    esp_lcd_touch_read_data(s_touch_handle);

    esp_lcd_touch_point_data_t tp_data[CONFIG_ESP_LCD_TOUCH_MAX_POINTS];
    bool touched = esp_lcd_touch_get_data(s_touch_handle, tp_data, &touchpad_cnt,
                                          CONFIG_ESP_LCD_TOUCH_MAX_POINTS) == ESP_OK &&
                   touchpad_cnt > 0;
    if (touched) {
        touchpad_x = tp_data[0].x;
        touchpad_y = tp_data[0].y;

        int32_t tx = touchpad_x;
        int32_t ty = touchpad_y;
        if (tx > EXAMPLE_LCD_H_RES - 1) tx = EXAMPLE_LCD_H_RES - 1;
        if (ty > EXAMPLE_LCD_V_RES - 1) ty = EXAMPLE_LCD_V_RES - 1;
        tx = TOUCH_CAL_CX + (tx - TOUCH_CAL_CX) * TOUCH_CAL_NUM / TOUCH_CAL_DEN;
        ty = TOUCH_CAL_CY + (ty - TOUCH_CAL_CY) * TOUCH_CAL_NUM / TOUCH_CAL_DEN;
        touchpad_x = (uint16_t)tx;
        touchpad_y = (uint16_t)ty;

        s_last_touch_x = touchpad_x;
        s_last_touch_y = touchpad_y;
    } else {
        touchpad_x = s_last_touch_x;
        touchpad_y = s_last_touch_y;
    }

    data->state = touched ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    data->point.x = touchpad_x;
    data->point.y = touchpad_y;

    for (uint8_t i = 0; i < s_touch_cb_count; i++) {
        if (s_touch_cbs[i].cb != NULL) {
            s_touch_cbs[i].cb(touched, touchpad_x, touchpad_y, s_touch_cbs[i].ctx);
        }
    }
}

/* 1. SPI DMA 传输完成中断回调（运行在 ISR 上下文） */
bool lvgl_port_notify_flush_ready(esp_lcd_panel_io_handle_t panel_io,
                                  esp_lcd_panel_io_event_data_t *edata,
                                  void *user_ctx)
{
    lv_display_t *disp = (lv_display_t *)user_ctx;
    if (disp != NULL) {
        lv_display_flush_ready(disp);
    }
    return false;
}

/* 2. 供 display_init() 获取上下文指针 */
void *lvgl_port_get_flush_ctx(void)
{
    return (void *)s_disp;
}

/* 3. CO5300 QSPI 硬件窗口偶数对齐回调（防止局部刷新坐标奇数导致偏移/花屏） */
static void lvgl_rounder_event_cb(lv_event_t *e)
{
    lv_area_t *area = lv_event_get_invalidated_area(e);
    if (area == NULL) {
        return;
    }
    /* 起始坐标向下对齐到偶数，结束坐标向上对齐到奇数（保证宽高为偶数） */
    area->x1 = area->x1 & ~1;
    area->y1 = area->y1 & ~1;
    area->x2 = (area->x2 & ~1) + 1;
    area->y2 = (area->y2 & ~1) + 1;
}

/* 4. LVGL v9 显示刷新回调 */
static void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    if (s_panel_handle == NULL) {
        lv_display_flush_ready(disp);
        return;
    }

    int x1 = area->x1;
    int y1 = area->y1;
    int x2 = area->x2;
    int y2 = area->y2;
    const int64_t flush_t0 = esp_timer_get_time();

#if LCD_BIT_PER_PIXEL == 16
    /* QSPI SPI 主机发送 RGB565 需要交换高低字节 */
    uint32_t px_cnt = (uint32_t)(x2 - x1 + 1) * (uint32_t)(y2 - y1 + 1);
    lv_draw_sw_rgb565_swap(px_map, px_cnt);
#endif

    /* 启动异步 DMA 传输，注意 esp_lcd_panel_draw_bitmap 的 x_end/y_end 为开区间 (+1) */
    esp_lcd_panel_draw_bitmap(s_panel_handle, x1, y1, x2 + 1, y2 + 1, px_map);
    const uint32_t flush_dt = (uint32_t)(esp_timer_get_time() - flush_t0);
    s_flush_us_sum += flush_dt;
    s_flush_cnt++;
    if (flush_dt > s_flush_us_max) {
        s_flush_us_max = flush_dt;
    }
    /* 注意：此处不调用 lv_display_flush_ready(disp)，由 DMA 完成中断 lvgl_port_notify_flush_ready 触发 */
}

/* 5. LVGL tick：直接读硬件时间（搬自上游 lvgl_port.c）。
   ⚠ 不要用"esp_timer 每 2ms 回调 lv_tick_inc(2)"的旧方案：IDF 6.1 的
   esp_timer 任务派发通道在混用 ISR 派发定时器时可能永久停摆（上游实测
   整屏定格，见其 ideas_and_exps/DISPLAY_FREEZE_TRIAGE.md），且每秒白耗
   500 次中断。lv_tick_set_cb 必须在 lv_init() 之后调用（lv_init 会清零
   tick_get_cb）。 */
static uint32_t lvgl_port_tick_cb(void)
{
    const int64_t now_us = (s_tick_pause_start_us >= 0)
                               ? s_tick_pause_start_us
                               : esp_timer_get_time();
    return (uint32_t)((now_us - s_tick_paused_total_us) / 1000);
}

/* 6. LVGL 主循环任务（延迟钳位取上游值：空闲时最长睡 500ms 省电，
   忙时最短 1ms——配合 FREERTOS_HZ=1000 才有意义） */
static void lvgl_port_task(void *arg)
{
    ESP_LOGI(TAG, "Starting LVGL task");
    uint32_t task_delay_ms = 500;

    /* 串口 fps 采样：每 2s 取刷新计数差值换算（见 s_refr_cnt 注释） */
    int64_t fps_window_start_us = esp_timer_get_time();
    uint32_t fps_last_cnt = 0;
    uint32_t fps_last_val = 0;

    while (1) {
        if (lvgl_port_lock(0)) {
            const int64_t h0 = esp_timer_get_time();
            task_delay_ms = lv_timer_handler();
            const uint32_t hd = (uint32_t)(esp_timer_get_time() - h0);
            lvgl_port_unlock();
            s_handler_us_sum += hd;
            s_handler_cnt++;
            if (hd > s_handler_us_max) {
                s_handler_us_max = hd;
            }
        }
        if (task_delay_ms > 500) {
            task_delay_ms = 500;
        } else if (task_delay_ms < 1) {
            task_delay_ms = 1;
        }

        const int64_t now_us = esp_timer_get_time();
        if (now_us - fps_window_start_us >= 2000000) {
            const uint32_t cnt = s_refr_cnt;
            const uint32_t dt_us = (uint32_t)(now_us - fps_window_start_us);
            const uint32_t fps = (cnt - fps_last_cnt) * 1000000 / dt_us;
            const uint32_t min_d = s_min_delta_us;
            const uint32_t peak = (min_d != 0 && min_d != 0xFFFFFFFFu)
                                      ? (1000000u / min_d)
                                      : 0;
            s_min_delta_us = 0xFFFFFFFFu;
            /* 静止时不打日志刷屏；从动到静的第一条 fps=0 保留，便于看尾帧 */
            if (fps > 0 || fps_last_val > 0) {
                const uint32_t hc = s_handler_cnt ? s_handler_cnt : 1;
                const uint32_t fc = s_flush_cnt ? s_flush_cnt : 1;
                ESP_LOGI(TAG,
                         "fps=%u peak=%u anim=%u | handler avg=%u max=%u us "
                         "(%u) | flush avg=%u max=%u us (%u bands)",
                         (unsigned)fps, (unsigned)peak,
                         (unsigned)lv_anim_count_running(),
                         (unsigned)(s_handler_us_sum / hc),
                         (unsigned)s_handler_us_max, (unsigned)s_handler_cnt,
                         (unsigned)(s_flush_us_sum / fc),
                         (unsigned)s_flush_us_max, (unsigned)s_flush_cnt);
            }
            fps_last_cnt = cnt;
            fps_last_val = fps;
            s_handler_us_sum = 0;
            s_handler_us_max = 0;
            s_handler_cnt = 0;
            s_flush_us_sum = 0;
            s_flush_us_max = 0;
            s_flush_cnt = 0;
            fps_window_start_us = now_us;
        }

        vTaskDelay(pdMS_TO_TICKS(task_delay_ms));
    }
}

void lvgl_port_init(void)
{
    s_lvgl_mux = xSemaphoreCreateRecursiveMutex();
    assert(s_lvgl_mux != NULL);

    lv_init();

    /* tick 必须在 lv_init() 之后注册（lv_init 会清零 lv_global_t） */
    lv_tick_set_cb(lvgl_port_tick_cb);
    mem_log_mark("lv_init");

    /* 创建 460x460 显示实例（必须在 display_init 之前创建，使 s_disp 非空） */
    s_disp = lv_display_create(EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES);
    assert(s_disp != NULL);

    lv_display_set_flush_cb(s_disp, lvgl_flush_cb);
    lv_display_add_event_cb(s_disp, lvgl_rounder_event_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    lv_display_add_event_cb(s_disp, lvgl_render_event_cb, LV_EVENT_RENDER_START, NULL);

    /* 双缓冲：V_RES/10（460×46×2B ≈ 41KB/块，双缓冲 83KB）——无线共存配置档：
       WiFi/BT 控制器与 DMA 必须吃内部 RAM（WiFi 峰值 ~65KB、BT ~13KB DMA +
       >21KB 连续块），/4 的 211KB 会挤死它们；/10 是上游 BT 共存验证档，
       XIP from PSRAM 下滚动仍 40fps。必须内部 DMA RAM——SPI 直发，否则每块
       触发 bounce 分配 + memcpy。
       ⚠ 字节数向上取整到 64B 且按 LV_DRAW_BUF_ALIGN 对齐分配：PPA 要求
       out.buffer 与 buffer_size 都按 cache line 对齐，否则驱动内部 msync
       会越过缓冲尾部（搬自上游 d7d6fb0）。
       ⚠ 分配逐级回退（/10 → /12 → /16）：DMA 连续块不够时降档并打日志，
       不 assert 挂启动。 */
    static const uint8_t k_divs_radio[] = { 16, 12, 10 };
    /* 上次 WiFi/BT 为开：启动时要把内部 RAM 留给协议栈，绘制缓冲降到 /16，
       否则 WiFi 初始化会因最大连续块不足失败（ESP_ERR_NO_MEM）。 */
    /* 固定 /16：WiFi/BT 需要内部 RAM 的 64KB 连续块，/10 在 UI 建好后
       最大连续块只剩 ~31KB，运行中开启无线会 ESP_ERR_NO_MEM。 */
    const uint8_t *k_buf_divs = k_divs_radio;
    const size_t k_buf_div_count = 3;
    uint8_t *buf1 = NULL;
    uint8_t *buf2 = NULL;
    size_t buf_size_bytes = 0;
    for (size_t i = 0; i < k_buf_div_count; i++) {
        const size_t bytes =
            ((size_t)EXAMPLE_LCD_H_RES * (EXAMPLE_LCD_V_RES / k_buf_divs[i])
             * LV_COLOR_FORMAT_GET_SIZE(LV_COLOR_FORMAT_RGB565) + 63u)
            & ~(size_t)63u;
        buf1 = heap_caps_aligned_alloc(LV_DRAW_BUF_ALIGN, bytes,
                                       MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (buf1 == NULL) {
            ESP_LOGW(TAG, "draw buf1 分配失败（V_RES/%u，%u B），降档重试",
                     (unsigned)k_buf_divs[i], (unsigned)bytes);
            continue;
        }
        buf2 = heap_caps_aligned_alloc(LV_DRAW_BUF_ALIGN, bytes,
                                       MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (buf2 == NULL) {
            ESP_LOGW(TAG, "draw buf2 分配失败（V_RES/%u），降档重试",
                     (unsigned)k_buf_divs[i]);
            heap_caps_free(buf1);
            buf1 = NULL;
            continue;
        }
        buf_size_bytes = bytes;
        ESP_LOGI(TAG, "draw buffers: V_RES/%u (%u B/块, 双缓冲 %u B, "
                      "DMA 余量 %u B, 最大连续块 %u B)",
                 (unsigned)k_buf_divs[i], (unsigned)bytes, (unsigned)(bytes * 2),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
        break;
    }
    assert(buf1 != NULL && buf2 != NULL && buf_size_bytes != 0);

    lv_display_set_buffers(s_disp, buf1, buf2, buf_size_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    mem_log_mark("draw_bufs");

    /* PPA 混合加速：必须在显示对象与绘制缓冲就绪之后、LVGL 任务开始渲染之前 */
    lvgl_ppa_accel_init(s_disp);

    /* 触摸输入设备：句柄未就绪时读回调返回未按下 */
    lv_indev_t *indev = lv_indev_create();
    assert(indev != NULL);
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, lvgl_touchpad_read_cb);
    /* 手表上要"一碰就走"：死区从默认 10px 收到 4px；
       throw 从默认 10 降到 5，松手惯性更大，快甩能可靠跨页而不是回弹。 */
    lv_indev_set_scroll_limit(indev, 4);
    lv_indev_set_scroll_throw(indev, 5);

    /* tick 已由 lv_tick_set_cb() 接到硬件时间，不再创建 esp_timer 喂 lv_tick_inc */
    mem_log_mark("lvgl_port");
}

void lvgl_port_start(esp_lcd_panel_handle_t panel_handle)
{
    s_panel_handle = panel_handle;
    /* 栈 12KB（上游值）：LVGL 9 绘制管线深，8KB 在重页面渲染时有溢出风险；
       固定 Core 1：WiFi 任务 prio 23 在 Core 0（beacon 每 102ms 抢占），
       LVGL 躲到 Core 1；BT 也在 Core 1 但未连接时负载极轻 */
    xTaskCreatePinnedToCore(lvgl_port_task, "lvgl_task", 12 * 1024, NULL, 5,
                            &s_lvgl_task, 1);
}

void lvgl_port_register_touch_cb(lvgl_port_touch_cb_t cb, void *user_ctx)
{
    if (cb == NULL || s_touch_cb_count >= TOUCH_CB_MAX) {
        return;
    }
    for (uint8_t i = 0; i < s_touch_cb_count; i++) {
        if (s_touch_cbs[i].cb == cb && s_touch_cbs[i].ctx == user_ctx) {
            return;
        }
    }
    s_touch_cbs[s_touch_cb_count].cb = cb;
    s_touch_cbs[s_touch_cb_count].ctx = user_ctx;
    s_touch_cb_count++;
}

void lvgl_port_unregister_touch_cb(lvgl_port_touch_cb_t cb, void *user_ctx)
{
    if (cb == NULL) {
        return;
    }
    for (uint8_t i = 0; i < s_touch_cb_count; i++) {
        if (s_touch_cbs[i].cb == cb && s_touch_cbs[i].ctx == user_ctx) {
            s_touch_cbs[i] = s_touch_cbs[s_touch_cb_count - 1];
            s_touch_cb_count--;
            return;
        }
    }
}

void lvgl_port_suspend(void)
{
    if (s_lvgl_task == NULL || s_suspended) {
        return;
    }
    /* 绝不能在 LVGL 任务自身上调用 vTaskSuspend，否则整条 UI 链路直接冻死 */
    if (xTaskGetCurrentTaskHandle() == s_lvgl_task) {
        ESP_LOGW(TAG, "lvgl_port_suspend called from LVGL task, ignored");
        return;
    }

    const bool was_paused = (s_tick_pause_start_us >= 0);
    if (!was_paused) {
        s_tick_pause_start_us = esp_timer_get_time();
    }

    /* ⚠ 关键：先拿 LVGL 递归锁，等当前 lv_timer_handler 结束。
       LVGL 任务在 handler 里会读触摸（I2C0，和 AXP2101 共用）并刷屏；
       若直接 vTaskSuspend，任务会带着 s_lvgl_mux 和 I2C 总线锁一起冻住：
         · 息屏后 PMU 中断任务读不到按键 → 双键亮屏偶发失效；
         · 亮屏时 lvgl_port_lock 永久阻塞 → 屏幕不亮、按键任务卡死；
         · 关机时 axp2101_power_off 等 I2C 锁超时 → 关不了机。 */
    if (s_lvgl_mux == NULL ||
        xSemaphoreTakeRecursive(s_lvgl_mux, pdMS_TO_TICKS(1000)) != pdTRUE) {
        ESP_LOGE(TAG, "LVGL busy >1000ms, refuse to suspend (would deadlock I2C/LVGL)");
        if (!was_paused) {
            s_tick_pause_start_us = -1;
        }
        return;
    }

    vTaskSuspend(s_lvgl_task);
    xSemaphoreGiveRecursive(s_lvgl_mux);
    s_suspended = true;
    ESP_LOGI(TAG, "LVGL task suspended (handler idle, buses released)");
}

void lvgl_port_resume(void)
{
    if (s_tick_pause_start_us >= 0) {
        s_tick_paused_total_us += esp_timer_get_time() - s_tick_pause_start_us;
        s_tick_pause_start_us = -1;
    }
    if (s_lvgl_task != NULL && s_suspended) {
        s_suspended = false;
        vTaskResume(s_lvgl_task);
        ESP_LOGI(TAG, "LVGL task resumed");
    }
}

bool lvgl_port_is_suspended(void)
{
    return s_suspended;
}

bool lvgl_port_lock(uint32_t timeout_ms)
{
    if (s_lvgl_mux == NULL) {
        return false;
    }
    TickType_t ticks = (timeout_ms == 0) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTakeRecursive(s_lvgl_mux, ticks) == pdTRUE;
}

void lvgl_port_unlock(void)
{
    if (s_lvgl_mux != NULL) {
        xSemaphoreGiveRecursive(s_lvgl_mux);
    }
}

void lvgl_port_set_touch_handle(esp_lcd_touch_handle_t tp)
{
    s_touch_handle = tp;
}

/* 真实 CPU idle%：LVGL 自带的 lv_os_get_idle_percent 依赖 trace 钩子，
   ESP-IDF 的 FreeRTOS 没接，恒返回 0 → perf monitor 恒显 CPU 100%。
   这里改用两核 IDLE 任务的 run-time 计数器（esp_timer 时基，µs）差分。
   通过 CMake 把 LV_SYSMON_GET_IDLE 宏指到本函数（见 main/CMakeLists.txt）。 */
uint32_t lvgl_port_idle_percent(void)
{
    static uint32_t s_prev_idle, s_prev_us;
    uint32_t idle = 0;
    for (int core = 0; core < configNUMBER_OF_CORES; core++) {
        TaskStatus_t ts;
        vTaskGetInfo(xTaskGetIdleTaskHandleForCore(core), &ts, pdFALSE, eInvalid);
        idle += ts.ulRunTimeCounter;
    }
    const uint32_t now = (uint32_t)esp_timer_get_time();
    uint32_t pct = 0;
    if (s_prev_us != 0 && now > s_prev_us) {
        const uint64_t dt = (uint64_t)(now - s_prev_us) * configNUMBER_OF_CORES;
        pct = (uint32_t)((uint64_t)(idle - s_prev_idle) * 100 / dt);
        if (pct > 100) {
            pct = 100;
        }
    }
    s_prev_idle = idle;
    s_prev_us = now;
    return pct;
}
