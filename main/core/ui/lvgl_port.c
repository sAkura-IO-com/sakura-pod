#include "core/ui/lvgl_port.h"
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
/* 触摸句柄：异步初始化，就绪前为 NULL */
static esp_lcd_touch_handle_t s_touch_handle = NULL;

/* 触摸校准：以屏幕中心为锚收缩，30/30 即关闭 */
#define TOUCH_CAL_NUM  29
#define TOUCH_CAL_DEN  30
#define TOUCH_CAL_CX   (EXAMPLE_LCD_H_RES / 2)
#define TOUCH_CAL_CY   (EXAMPLE_LCD_V_RES / 2)

static uint16_t s_last_touch_x = 0;
static uint16_t s_last_touch_y = 0;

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

#if LCD_BIT_PER_PIXEL == 16
    /* QSPI SPI 主机发送 RGB565 需要交换高低字节 */
    uint32_t px_cnt = (uint32_t)(x2 - x1 + 1) * (uint32_t)(y2 - y1 + 1);
    lv_draw_sw_rgb565_swap(px_map, px_cnt);
#endif

    /* 启动异步 DMA 传输，注意 esp_lcd_panel_draw_bitmap 的 x_end/y_end 为开区间 (+1) */
    esp_lcd_panel_draw_bitmap(s_panel_handle, x1, y1, x2 + 1, y2 + 1, px_map);
    /* 注意：此处不调用 lv_display_flush_ready(disp)，由 DMA 完成中断 lvgl_port_notify_flush_ready 触发 */
}

/* 5. 2ms 心跳时钟 */
static void lvgl_tick_cb(void *arg)
{
    lv_tick_inc(2);
}

/* 6. LVGL 主循环任务 */
static void lvgl_port_task(void *arg)
{
    ESP_LOGI(TAG, "Starting LVGL task");
    uint32_t task_delay_ms = 10;

    while (1) {
        if (lvgl_port_lock(0)) {
            task_delay_ms = lv_timer_handler();
            lvgl_port_unlock();
        }
        if (task_delay_ms > 20) {
            task_delay_ms = 20;
        } else if (task_delay_ms < 2) {
            task_delay_ms = 2;
        }
        vTaskDelay(pdMS_TO_TICKS(task_delay_ms));
    }
}

void lvgl_port_init(void)
{
    s_lvgl_mux = xSemaphoreCreateRecursiveMutex();
    assert(s_lvgl_mux != NULL);

    lv_init();

    /* 创建 460x460 显示实例（必须在 display_init 之前创建，使 s_disp 非空） */
    s_disp = lv_display_create(EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES);
    assert(s_disp != NULL);

    lv_display_set_flush_cb(s_disp, lvgl_flush_cb);
    lv_display_add_event_cb(s_disp, lvgl_rounder_event_cb, LV_EVENT_INVALIDATE_AREA, NULL);

    /* 在 512KB 片上内部 SRAM 中申请双缓冲（每次 1/10 屏高度 = 460 * 46 * 2B ≈ 42.3KB × 2） */
    size_t bytes_per_pixel = LCD_BIT_PER_PIXEL / 8;
    size_t buf_size_bytes = EXAMPLE_LCD_H_RES * (EXAMPLE_LCD_V_RES / 10) * bytes_per_pixel;

    void *buf1 = heap_caps_malloc(buf_size_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    void *buf2 = heap_caps_malloc(buf_size_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    assert(buf1 != NULL && buf2 != NULL);

    lv_display_set_buffers(s_disp, buf1, buf2, buf_size_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);

    /* 触摸输入设备：句柄未就绪时读回调返回未按下 */
    lv_indev_t *indev = lv_indev_create();
    assert(indev != NULL);
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, lvgl_touchpad_read_cb);

    /* 启动 2ms 高精度定时器 */
    const esp_timer_create_args_t tick_timer_args = {
        .callback = &lvgl_tick_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "lvgl_tick",
        .skip_unhandled_events = true,
    };
    esp_timer_handle_t tick_timer = NULL;
    ESP_ERROR_CHECK(esp_timer_create(&tick_timer_args, &tick_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(tick_timer, 2000));
}

void lvgl_port_start(esp_lcd_panel_handle_t panel_handle)
{
    s_panel_handle = panel_handle;
    /* 分配 8KB 栈空间，固定在 Core 1 运行 LVGL 渲染 */
    xTaskCreatePinnedToCore(lvgl_port_task, "lvgl_task", 8192, NULL, 5, NULL, 1);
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
