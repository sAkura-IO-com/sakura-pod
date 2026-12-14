#include "esp_log.h"
#include "core/api/pod.h"
#include "core/diag/mem_log.h"
#if CONFIG_POD_AUDIO_SELFTEST
#include "core/diag/audio_selftest.h"
#endif
#if CONFIG_POD_FONT_CHARSET_DUMP
#include "core/diag/font_charset_dump.h"
#endif
#if CONFIG_POD_COVER_STRESS
#include "core/diag/cover_stress.h"
#endif
#include "core/hardware/display.h"
#include "core/hardware/power/boot_reason.h"
#include "core/hardware/power/button_service.h"
#include "core/hardware/rtc.h"
#include "core/hardware/touch.h"
#include "core/net/net_infra.h"
#include "core/net/net_log.h"
#include <stdio.h>
#include <sys/stat.h>
#include "core/storage/config_store.h"
#include "core/storage/assets.h"
#include "core/ui/charge_ui.h"
#include "core/ui/lvgl_mem.h"
#include "core/ui/lvgl_port.h"
#include "core/ui/ui.h"
#include "core/ui/ui_fido_prompt.h"
#include "core/ui/apps/app_music.h"
#include "core/ui/apps/app_novel.h"
#include "core/utils/deep_worker.h"
#include "core/utils/key_handler.h"
#include "core/utils/power_service.h"
#include "core/utils/sleep_timer.h"
#if CONFIG_POD_POWER_SELFTEST
#include "core/utils/blind_op.h"
#endif
#include "danmaku.h"
#include "core/utils/task_psram.h"
#include "freertos/FreeRTOS.h"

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
    button_service_init();
    key_handler_init();
    mem_log_mark("touch_ready");
    ESP_LOGI(TAG, "Touch input attached to LVGL");
}

extern "C" void app_main(void)
{
    mem_log_init();

    /* 0.1 配置存储：音量/亮度/布局等；音频与 UI 都依赖它 */
    config_store_init();
    mem_log_mark("config_store");

    /* 0.3 网络日志：安装在 config_store 之后，读取 NVS 开关。 */
    net_log_init();
    mem_log_mark("net_log");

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

    /* 3.1 字体/主题与 LVGL 内存策略先就绪：充电界面与正常 UI 共用。
           LVGL 对象全放 PSRAM，给 WiFi 留内部连续块。 */
    if (lvgl_port_lock(0)) {
        lvgl_mem_set_internal_prefer(false);
        ui_font_init();
        ui_font_init_fallback();
        ui_theme_init(lv_display_get_default());
        lvgl_port_unlock();
    }
    mem_log_mark("ui_font");

    /* 3.2 触摸驱动建立 I2C0 总线；RTC/AXP2101 复用该总线。
           充电模式只用到 PMU/RTC，不注册触摸回调（避免按键服务与充电监控抢键）。 */
    touch_init();
    rtc_init();
    pod_power_init();
    boot_reason_init();
    mem_log_mark("power_hw");

    /* 3.3 插充电器开机 / 插着电关机后重启：只进充电界面，不初始化音频/SD/曲库 */
    if (charge_ui_boot_requested()) {
        boot_reason_clear_charge_ui_request();
        charge_ui_start();
        ESP_LOGI(TAG, "charge-only boot: audio/SD/library skipped");
        return;
    }

    /* 3.4 低电开机保护：<=2% 且未插电时提示 5 秒，期间插电则进充电界面 */
    bool charger_plugged = false;
    if (charge_ui_low_battery_boot(&charger_plugged)) {
        if (charger_plugged) {
            charge_ui_start();
        }
        return;
    }

    /* 3.5 WiFi 基础设施在正常启动路径才创建；默认关闭，控制中心按需初始化 */
    net_infra_init();
    mem_log_mark("net_infra");

    /* 3.6 正常 UI 首帧，避免自动息屏守护在 SD/曲库初始化期间把屏幕关掉。 */
    if (lvgl_port_lock(0)) {
        ui_init();
        mem_log_mark("ui_init");

        lv_refr_now(NULL);
        ESP_ERROR_CHECK(display_set_brightness(config_store_get_brightness()));
        lvgl_port_unlock();
    }
    mem_log_mark("first_frame");
    esp_log_level_set("*", ESP_LOG_INFO);

    /* 4. 电源与音频服务在首帧后启动，曲库后台任务随后异步加载。 */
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

    touch_register_ready_cb(on_touch_ready, NULL);
    mem_log_mark("touch_task");

    pod_fs_init();
    mem_log_mark("pod_fs");
    {
        struct stat st;
        if (stat("/sdcard/dict_pinyin.dat", &st) != 0) {
            size_t dlen = 0;
            const void *ddata = assets_binfont_get(0x44494354u, &dlen);
            if (ddata != NULL && dlen > 0) {
                FILE *dfp = fopen("/sdcard/dict_pinyin.dat", "wb");
                if (dfp != NULL) {
                    fwrite(ddata, 1, dlen, dfp);
                    fclose(dfp);
                    ESP_LOGI("main", "provisioned /sdcard/dict_pinyin.dat (%u B)", (unsigned)dlen);
                }
            }
        }
    }

    music_library_start();
    mem_log_mark("music_boot");

#if CONFIG_TH08_AUTOSTART
    task_create_psram_stack(
        [](void *) {
            vTaskDelay(pdMS_TO_TICKS(12000));
            char reason[160] = {0};
            ESP_LOGW("th08_auto", "autostart: %s",
                     danmaku_data_available(reason, sizeof(reason)) ? "data ok"
                                                                    : reason);
            danmaku_session_run();
            ESP_LOGW("th08_auto", "session returned: %s",
                     danmaku_last_error());
            task_psram_exit();
        },
        "th08_auto", 512 * 1024, NULL, 6, NULL, 0);
#endif

    /* Pico Keys / FIDO 密钥栈：首帧、音频、SD 之后启动，避免与 DMA/显示初始化
     * 争抢内部内存。它使用独立 part0 分区，不触碰 SD。 */
    if (pod_fido_start() != 0) {
        ESP_LOGW(TAG, "FIDO stack failed to start");
    }
    mem_log_mark("fido");

    /* UP 全局提示：任何页面（含息屏）出现密钥确认请求时全屏提示并唤醒。 */
    ui_fido_prompt_start();

#if CONFIG_POD_COVER_STRESS
    cover_stress_start();
#endif

#if CONFIG_POD_FONT_CHARSET_DUMP
    font_charset_dump();
#endif

    /* WiFi 在首帧和 SD 挂载之后恢复，避免与 UI 构建及 DMA 初始化争抢内存。 */
    net_infra_restore_saved();
#if CONFIG_POD_AUDIO_SELFTEST
    audio_selftest_start();
#endif
#if CONFIG_POD_NOVEL_SELFTEST
    novel_selftest_start();
#endif

#if CONFIG_POD_UI_SELFTEST
    if (lvgl_port_lock(0)) {
        const char *ids[] = { "settings", "wifi", "music", "about" };
        for (int i = 0; i < 4; i++) {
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
