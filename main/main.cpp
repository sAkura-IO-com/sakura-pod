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
#include "core/storage/assets.h"
#include "core/storage/config_store.h"
#include "core/ui/lvgl_mem.h"
#include "core/ui/lvgl_port.h"
#include "core/ui/ui.h"
#include "core/ui/apps/app_music.h"
#include "core/utils/deep_worker.h"
#include "core/utils/key_handler.h"
#include "core/utils/power_service.h"
#include "core/utils/sleep_timer.h"
#if CONFIG_POD_POWER_SELFTEST
#include "core/utils/blind_op.h"
#endif

static const char *TAG = "main";
static esp_lcd_panel_handle_t s_boot_panel;

static void display_boot_task(void *arg)
{
    TaskHandle_t caller = (TaskHandle_t)arg;
    s_boot_panel = display_init();
    xTaskNotifyGive(caller);
    vTaskDelete(NULL);
}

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

    /* AMOLED 的上电/复位等待与配置、deep worker、LVGL 初始化重叠。 */
    const TaskHandle_t caller = xTaskGetCurrentTaskHandle();
    const BaseType_t display_async =
        xTaskCreatePinnedToCore(display_boot_task, "display_boot", 8192,
                                (void *)caller, 5, NULL, 0) == pdPASS;
    if (!display_async) {
        s_boot_panel = display_init();
    }
    /* 分区 mmap 与屏幕上电等待重叠，后续字体回退直接复用结果。 */
    assets_init();

    config_store_init();
    mem_log_mark("config_store");
    deep_worker_init();
    mem_log_mark("deep_worker");

    lvgl_port_init();
    if (display_async) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
    mem_log_mark("display");
    lvgl_port_start(s_boot_panel);
    mem_log_mark("lvgl_task");

    /* 早期首屏直接使用真实音乐首页；曲库、SD 和无线在画面点亮后继续初始化。 */
    if (lvgl_port_lock(0)) {
        lvgl_mem_set_internal_prefer(false);
        ui_font_init();
        ui_font_init_fallback();
        mem_log_mark("ui_font_fallback");
        ui_theme_init(lv_display_get_default());
        ui_init();
        lv_refr_now(NULL);
        ESP_ERROR_CHECK(display_set_brightness(config_store_get_brightness()));
        lvgl_port_unlock();
    }
    mem_log_mark("first_frame");
    esp_log_level_set("*", ESP_LOG_INFO);

    /* 先建无线基础设施（不启射频），确保随后启用的按键关机不会漏掉无线电拆除。 */
    net_infra_init();
    mem_log_mark("net_infra");

    power_service_init();
    mem_log_mark("power_service");
    pod_audio_init();
    mem_log_mark("pod_audio");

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

    touch_init();
    touch_register_ready_cb(on_touch_ready, NULL);
    mem_log_mark("touch_task");

    /* 首屏已点亮，但无线尚未启动：此时挂载 SD，避免与协议栈争抢 DMA 连续块。 */
    pod_fs_init();
    mem_log_mark("pod_fs");

#if CONFIG_POD_FONT_CHARSET_DUMP
    font_charset_dump();
#endif

    music_library_start();
    mem_log_mark("music_boot");

    /* 射频在首屏和 SD 挂载之后恢复，避免与 UI 构建及 DMA 初始化争抢内存。 */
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
