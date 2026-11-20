#include "esp_log.h"
#include "core/api/pod.h"
#include "core/diag/mem_log.h"
#if CONFIG_POD_AUDIO_SELFTEST
#include "core/diag/audio_selftest.h"
#endif
#if CONFIG_POD_FONT_CHARSET_DUMP
#include "core/diag/font_charset_dump.h"
#endif
#include "core/hardware/display.h"
#include "core/hardware/power/boot_reason.h"
#include "core/hardware/power/button_service.h"
#include "core/hardware/rtc.h"
#include "core/hardware/touch.h"
#include "core/net/net_infra.h"
#include "core/storage/config_store.h"
#include "core/ui/lvgl_mem.h"
#include "core/ui/lvgl_port.h"
#include "core/ui/ui.h"
#include "core/utils/deep_worker.h"
#include "core/utils/key_handler.h"
#include "core/utils/power_service.h"
#include "core/utils/sleep_timer.h"
#if CONFIG_POD_POWER_SELFTEST
#include "core/utils/blind_op.h"
#endif

static const char *TAG = "main";

#if CONFIG_POD_POWER_SELFTEST
static void power_selftest_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(8000));
    ESP_LOGW(TAG, "[selftest] screen off");
    power_service_screen_off();
    vTaskDelay(pdMS_TO_TICKS(1500));
    ESP_LOGW(TAG, "[selftest] start blind op");
    blind_op_start();
    vTaskDelay(pdMS_TO_TICKS(1500));
    ESP_LOGW(TAG, "[selftest] screen on");
    power_service_screen_on();
    vTaskDelay(pdMS_TO_TICKS(1000));
    ESP_LOGI(TAG, "[selftest] done");
    vTaskDelete(NULL);
}
#endif

/* 触摸异步初始化完成：把句柄交给 LVGL 输入设备 */
static void on_touch_ready(esp_lcd_touch_handle_t tp, void *ctx)
{
    (void)ctx;
    lvgl_port_set_touch_handle(tp);
    /* 复用触摸驱动建立的 I2C0 总线初始化 PCF85063A */
    rtc_init();
    /* AXP2101 电量/充电状态（同一个 I2C0） */
    pod_power_init();
    boot_reason_init();
    button_service_init();
    key_handler_init();
    mem_log_mark("touch_ready");
    ESP_LOGI(TAG, "Touch input attached to LVGL");
}

extern "C" void app_main(void)
{
    mem_log_init();

    /* 0. 无线基础设施先于 LVGL 建好（NVS/netif/控制任务）；WiFi/BT 默认
          关闭，控制中心开关按需初始化，关闭时回收内部 RAM（见 net_infra.c） */
    net_infra_init();
    mem_log_mark("net_infra");

    /* 0.1 配置存储：音量/亮度/布局等；音频与 UI 都依赖它 */
    config_store_init();
    mem_log_mark("config_store");

    /* 0.2 深路径执行器：息屏/亮屏/关机等深调用链必须在内部大栈任务里跑。
           必须在内部 RAM 碎片化前创建。 */
    deep_worker_init();
    mem_log_mark("deep_worker");

    /* 1. 先初始化 LVGL 端口（创建 s_disp 实例，供 display_init 注册 DMA 回调上下文） */
    lvgl_port_init();

    /* 2. 初始化 QSPI AMOLED 面板（此时亮度为 0，全黑防闪屏） */
    esp_lcd_panel_handle_t panel = display_init();
    mem_log_mark("display");

    /* 3. 绑定面板句柄并启动 LVGL 守护任务 */
    lvgl_port_start(panel);
    mem_log_mark("lvgl_task");

    /* 3.1 电源服务：CPU 调频 + 自动息屏 + 触摸活动统计 */
    power_service_init();
    mem_log_mark("power_service");
    pod_audio_init();
    mem_log_mark("pod_audio");

    /* 3.2 睡眠定时器（默认关闭，按 config_store 的 sleep_auto 决定是否开机自启） */
    sleep_timer_init();
    const uint32_t boot_sleep_min = sleep_timer_boot_autostart_min();
    if (boot_sleep_min > 0) {
        sleep_timer_set(boot_sleep_min);
        ESP_LOGI(TAG, "sleep timer auto started (%u min)",
                 (unsigned)boot_sleep_min);
    }

#if CONFIG_POD_POWER_SELFTEST
    xTaskCreatePinnedToCore(power_selftest_task, "pw_selftest", 4096, NULL, 3,
                            NULL, 0);
#endif

    /* 4. 触摸：异步初始化（含 400ms 复位），就绪后由回调接入 LVGL */
    touch_init();
    touch_register_ready_cb(on_touch_ready, NULL);
    mem_log_mark("touch_task");

    /* 4.1 TF 卡：4-bit SDMMC 挂载（无卡只打日志，不阻断开机） */
    pod_fs_init();
    mem_log_mark("pod_fs");

#if CONFIG_POD_FONT_CHARSET_DUMP
    font_charset_dump();
#endif

    /* 5. 在持有 LVGL 锁的情况下装配 UI、立即刷新并点亮屏幕 */
    if (lvgl_port_lock(0)) {
        /* 上次无线为开：LVGL 对象全放 PSRAM，给 WiFi/BT 留内部连续块 */
        /* WiFi/BT 需要内部 RAM 的 64KB 连续块：LVGL 对象统一放 PSRAM，
           保留内部堆给协议栈；绘制缓冲 /16 进一步留出连续空间。 */
        lvgl_mem_set_internal_prefer(false);

        /* TinyTTF 字体对象在 LVGL 锁内创建（内部走 lv_malloc） */
        ui_font_init();
        mem_log_mark("ui_font");

        ui_theme_init(lv_display_get_default());
        ui_init();
        mem_log_mark("ui_init");

        /* 强制同步刷出首帧，确保面板 GRAM 已有画面数据 */
        lv_refr_now(NULL);

        /* 恢复用户亮度（0~255），防止白屏闪烁且保证 SPI 总线互斥 */
        ESP_ERROR_CHECK(display_set_brightness(config_store_get_brightness()));

        lvgl_port_unlock();
    }

    mem_log_mark("first_frame");

    /* 5.0 恢复上次的 WiFi/BT 开关状态（异步；UI 首帧之后才启动协议栈） */
    net_infra_restore_saved();
#if CONFIG_POD_AUDIO_SELFTEST
    audio_selftest_start();
#endif

#if CONFIG_POD_UI_SELFTEST
    if (lvgl_port_lock(0)) {
        const char *ids[] = { "settings", "wifi", "bluetooth", "music", "about" };
        for (int i = 0; i < 5; i++) {
            ui_app_open(ui_app_find(ids[i]));
            lvgl_port_unlock();
            vTaskDelay(pdMS_TO_TICKS(600));
            lvgl_port_lock(0);
            ui_page_close();
        }
        ui_input_open("WiFi 密码", "", 16, true, NULL, NULL);
        lvgl_port_unlock();
    }
#endif

    ESP_LOGI(TAG, "UI initialized and backlight turned on.");
}
