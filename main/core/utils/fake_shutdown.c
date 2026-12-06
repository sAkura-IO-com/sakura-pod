#include "core/utils/fake_shutdown.h"

#include "core/ui/ui_font.h"
#include "core/api/pod_audio.h"
#include "core/hardware/audio/mp3_player.h"
#include "core/net/net_infra.h"
#include "core/hardware/power/axp2101.h"
#include "core/hardware/power/battery.h"
#include "core/hardware/power/boot_reason.h"
#include "core/hardware/display.h"
#include "core/hardware/sd_card.h"
#include "core/player/player_controller.h"
#include "core/storage/config_store.h"
#include "core/ui/lvgl_port.h"
#include "core/ui/apps/app_music.h"
#include "core/ui/ui_theme.h"
#include "core/utils/deep_worker.h"
#include "core/utils/power_service.h"

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

static const char *TAG = "fake_shutdown";

/* S31 关机流程（AXP2101 软关机，替代 S3 的 deepsleep 伪关机）
   ⚠ 顺序不能反 */

#define FS_UI_MIN_MS           500
#define FS_POWER_OFF_WAIT_MS  2500
#define FS_NET_WAIT_MS        5000

/* 关机流程互斥标志：长按电源键 / 睡眠定时器 / 低电策略可能同时触发，只允许一条流程执行（重复卸载 SD、重复写 NVS 都会出问题） */
static bool s_shutting_down = false;
static bool s_audio_shutdown_started;
static bool s_sd_unmounted;

/* 关机提示覆盖层与文字句柄（LVGL 对象只在持锁时访问） */
static lv_obj_t *s_overlay = NULL;
static lv_obj_t *s_msg_label = NULL;

/* 创建/重建全屏覆盖层：纯黑底 + 居中白色「正在关机...」 */
static void fake_shutdown_ui_build(const char *msg)
{
    if (s_overlay == NULL) {
        s_overlay = lv_obj_create(lv_layer_top());
        lv_obj_set_size(s_overlay, UI_SCREEN_W, UI_SCREEN_H);
        lv_obj_set_pos(s_overlay, 0, 0);
        lv_obj_set_style_bg_color(s_overlay, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(s_overlay, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(s_overlay, 0, 0);
        lv_obj_set_style_radius(s_overlay, 0, 0);
        lv_obj_set_style_pad_all(s_overlay, 0, 0);
        lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_scrollbar_mode(s_overlay, LV_SCROLLBAR_MODE_OFF);
    } else {
        lv_obj_clean(s_overlay);
    }

    /* 只留一行居中白字：不再有 S3 时代的「安全断开电源」黄色面板/图标，真关机由 PMU 自己完成，界面越简单越好 */
    s_msg_label = lv_label_create(s_overlay);
    lv_label_set_text(s_msg_label, msg);
    lv_obj_set_style_text_font(s_msg_label, ui_font_body(), 0);
    lv_obj_set_style_text_color(s_msg_label, lv_color_white(), 0);
    lv_obj_center(s_msg_label);

    /* 立即同步刷出这一帧：AMOLED 是存储型显示，之后即使挂起 LVGL，画面也会一直保留到 PMU 断电 */
    lv_refr_now(NULL);
}

/* 显示/更新关机提示（内部自动加锁） */
static void fake_shutdown_ui_show(const char *msg)
{
    if (lvgl_port_lock(1000)) {
        fake_shutdown_ui_build(msg);
        lvgl_port_unlock();
    } else {
        ESP_LOGE(TAG, "shutdown UI: LVGL lock timeout, continue without overlay");
    }
}

/* 关机执行体（deep_worker 任务上下文，内部 RAM 栈，可安全写 flash） */
static void fake_shutdown_run(void *arg)
{
    const char *msg = (arg != NULL) ? (const char *)arg : "正在关机...";

    /* 1. 提示并同步刷出；记下上屏时刻，后面补足最少可见时长 */
    fake_shutdown_ui_show(msg);
    const int64_t t_shown_us = esp_timer_get_time();
    ESP_LOGI(TAG, "shutdown: UI shown \"%s\", saving data", msg);

    /* 2. 保存现场：先存播放位置（内部会写 NVS 配置），再补写 "延迟落盘"的亮度/音量（顺序同旧版：反过来会多写一次 4KB 页） */
    if (!s_audio_shutdown_started) {
        player_controller_save_last_position();
        config_store_flush_pending(true);
        s_audio_shutdown_started = true;
    }

    /* 3. 先等音乐后台扫描/封面读取退出，boot 可能刚创建的 decoder 才能被后面的
     * stop/wait 屏障覆盖；超时保留 SD 挂载，允许重试。 */
    esp_err_t bg_err = music_background_quiesce(3000);
    if (bg_err != ESP_OK) {
        ESP_LOGE(TAG, "shutdown: music background busy (%s); SD kept mounted", esp_err_to_name(bg_err));
        music_background_resume();
        s_audio_shutdown_started = false;
        fake_shutdown_ui_show("关机失败\n请长按电源键重试");
        __atomic_store_n(&s_shutting_down, false, __ATOMIC_RELEASE);
        return;
    }

    /* 4. 无线电拆除与音频停止并行，避免 WiFi 断开等待叠加到关机末尾。 */
    const int64_t net_started_us = esp_timer_get_time();
    esp_err_t net_err = net_infra_shutdown_begin();
    if (net_err != ESP_OK) {
        ESP_LOGE(TAG, "shutdown radio start failed: %s", esp_err_to_name(net_err));
        music_background_resume();
        net_infra_shutdown_abort();
        s_audio_shutdown_started = false;
        fake_shutdown_ui_show("关机失败\n请长按电源键重试");
        __atomic_store_n(&s_shutting_down, false, __ATOMIC_RELEASE);
        return;
    }

    /* Gate every stream, notify all sessions, and wait for their producers.
     * Callbacks must not synchronously wait on this deep_worker to save config. */
    esp_err_t audio_err = pod_audio_shutdown(5000);
    /* Also join a music decoder that was opening/reading before it owned a stream. */
    mp3_player_stop();
    esp_err_t producer_err = mp3_player_wait_stopped(3000);
    if (audio_err != ESP_OK || producer_err != ESP_OK) {
        ESP_LOGE(TAG, "shutdown audio failed (%s, producer %s); recovering audio",
                 esp_err_to_name(audio_err), esp_err_to_name(producer_err));
        pod_audio_recover_after_failed_shutdown();
        music_background_resume();
        net_infra_shutdown_abort();
        s_audio_shutdown_started = false;
        fake_shutdown_ui_show("关机失败\n请长按电源键重试");
        __atomic_store_n(&s_shutting_down, false, __ATOMIC_RELEASE);
        return;
    }
    const int64_t net_elapsed_ms = (esp_timer_get_time() - net_started_us) / 1000;
    const uint32_t net_wait_ms = net_elapsed_ms >= FS_NET_WAIT_MS
                                     ? 1
                                     : (uint32_t)(FS_NET_WAIT_MS - net_elapsed_ms);
    net_err = net_infra_shutdown_wait(net_wait_ms);
    if (net_err != ESP_OK) {
        ESP_LOGE(TAG, "shutdown radio failed (%s); recovering audio", esp_err_to_name(net_err));
        net_infra_shutdown_abort();
        pod_audio_recover_after_failed_shutdown();
        music_background_resume();
        s_audio_shutdown_started = false;
        fake_shutdown_ui_show("关机失败\n请长按电源键重试");
        __atomic_store_n(&s_shutting_down, false, __ATOMIC_RELEASE);
        return;
    }

    /* 5. 挂起 LVGL：停止刷屏/触摸轮询/封面任务，保证卸载 SD 时没有别的任务还在读卡；屏幕保留最后一帧「正在关机...」 */
    lvgl_port_suspend();

    /* 6. 卸载 SD（FAT 落盘 + 释放 SDMMC 主机） */
    esp_err_t sd_err = s_sd_unmounted ? ESP_OK : sd_card_deinit();
    if (sd_err != ESP_OK) {
        ESP_LOGE(TAG, "sd_card_deinit failed: %s; recovering audio", esp_err_to_name(sd_err));
        lvgl_port_resume();
        pod_audio_recover_after_failed_shutdown();
        music_background_resume();
        s_audio_shutdown_started = false;
        fake_shutdown_ui_show("关机失败\n请长按电源键重试");
        __atomic_store_n(&s_shutting_down, false, __ATOMIC_RELEASE);
        return;
    }
    s_sd_unmounted = true;

    /* 7. 提示至少可见 250ms；前面的保存/停止/卸载通常已覆盖大部分时间。 */
    int64_t shown_ms = (esp_timer_get_time() - t_shown_us) / 1000;
    if (shown_ms < FS_UI_MIN_MS) {
        vTaskDelay(pdMS_TO_TICKS(FS_UI_MIN_MS - shown_ms));
    }

    /* 8. 发送 PMU 软关机命令：0x10[0]=1，PMU 关掉除 RTCLDO 外所有电源
       ⚠ 此时不能再调用 touch_power_off/删 I2C 总线——PMU 还在 I²C0 上 */
    ESP_LOGI(TAG, "shutdown: quiesced in %ld ms; sending PMU power-off",
             (long)((esp_timer_get_time() - t_shown_us) / 1000));
    ESP_LOGW(TAG, "shutdown: sending PMU power-off (0x10[0]=1)");
    esp_err_t err = axp2101_power_off();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "PMU power-off write failed: %s", esp_err_to_name(err));
    }

    /* 9. PMU 正常会在几十 ms 内断电；仍存活说明关机失败，恢复 LVGL/音频并显示原因 */
    vTaskDelay(pdMS_TO_TICKS(FS_POWER_OFF_WAIT_MS));
    ESP_LOGE(TAG, "PMU power-off did not cut power (write %s); recovering audio",
             esp_err_to_name(err));

    lvgl_port_resume();
    fake_shutdown_ui_show("关机失败，请长按电源键 4 秒");
    pod_audio_recover_after_failed_shutdown();
    music_background_resume();
    s_audio_shutdown_started = false;

    /* 允许用户再次长按重试（例如拔掉 USB 后再试一次） */
    __atomic_store_n(&s_shutting_down, false, __ATOMIC_RELEASE);
}

/* ------------------------------------------------------------------ */
/* 插着充电器关机 → 保存现场后重启进充电界面（不断电）                   */
/* ------------------------------------------------------------------ */

/* 为什么不断电：软件限充、电量计读数与低电保护都依赖固件常驻；PMU 断电后
   整夜插电会一路充到 4.2V。插电时的"关机"改为进充电界面待机：拔电真断电，
   按住上键 0.6s 回正常系统。 */
static void fake_charge_ui_run(void *arg)
{
    (void)arg;
    const char *msg = "正在进入充电界面...";

    fake_shutdown_ui_show(msg);
    const int64_t t_shown_us = esp_timer_get_time();
    ESP_LOGI(TAG, "charge-ui switch: UI shown, saving data");

    if (!s_audio_shutdown_started) {
        player_controller_save_last_position();
        config_store_flush_pending(true);
        s_audio_shutdown_started = true;
    }

    /* 等音乐后台退出、并行拆除无线电、停止解码与音频服务，并安全卸载 SD */
    (void)music_background_quiesce(2000);
    esp_err_t net_err = net_infra_shutdown_begin();
    esp_err_t audio_err = pod_audio_shutdown(3000);
    mp3_player_stop();
    esp_err_t producer_err = mp3_player_wait_stopped(2000);
    if (audio_err != ESP_OK || producer_err != ESP_OK) {
        ESP_LOGW(TAG, "charge-ui: audio stop incomplete (%s, producer %s)",
                 esp_err_to_name(audio_err), esp_err_to_name(producer_err));
    }
    if (net_err == ESP_OK) {
        (void)net_infra_shutdown_wait(3000);
    }

    esp_err_t err = boot_reason_request_charge_ui();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "charge-ui flag write failed (%s), fall back to PMU power-off",
                 esp_err_to_name(err));
        fake_shutdown_run(NULL);
        return;
    }

    int64_t shown_ms = (esp_timer_get_time() - t_shown_us) / 1000;
    if (shown_ms < FS_UI_MIN_MS) {
        vTaskDelay(pdMS_TO_TICKS(FS_UI_MIN_MS - shown_ms));
    }
    lvgl_port_suspend();
    if (!s_sd_unmounted) {
        if (sd_card_deinit() == ESP_OK) {
            s_sd_unmounted = true;
        }
    }
    ESP_LOGW(TAG, "restarting into charge-only UI (PMU stays on)");
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
}

static void fake_charge_ui_start(const char *reason)
{
    if (__atomic_exchange_n(&s_shutting_down, true, __ATOMIC_ACQ_REL)) {
        ESP_LOGW(TAG, "shutdown already in progress, ignore (%s)", reason);
        return;
    }
    ESP_LOGW(TAG, "=== charge-ui switch requested: %s ===", reason);

    if (power_service_is_screen_off()) {
        ESP_LOGI(TAG, "screen off, waking up to show charge-ui message");
        power_service_screen_on();
    }

    if (!deep_worker_call(fake_charge_ui_run, NULL)) {
        ESP_LOGE(TAG, "deep_worker unavailable, PMU power-off without switch chain");
        __atomic_store_n(&s_shutting_down, false, __ATOMIC_RELEASE);
        if (axp2101_power_off() != ESP_OK) {
            ESP_LOGE(TAG, "PMU power-off failed as well, device keeps running");
        }
    }
}

/* 统一入口：先亮屏（若已息屏），再委托 deep_worker 执行关机链 */
static void fake_shutdown_start_msg(const char *reason, const char *msg)
{
    if (__atomic_exchange_n(&s_shutting_down, true, __ATOMIC_ACQ_REL)) {
        ESP_LOGW(TAG, "shutdown already in progress, ignore (%s)", reason);
        return;
    }
    ESP_LOGW(TAG, "=== shutdown requested: %s ===", reason);

    /* 息屏时先亮屏，否则用户看不到「正在关机...」（显示 RAM 内容虽然在，但面板处于 SLEEP IN，不重新初始化不会亮）
       ⚠ 必须在 deep_worker_call 之前做 */
    if (power_service_is_screen_off()) {
        ESP_LOGI(TAG, "screen off, waking up to show shutdown message");
        power_service_screen_on();
    }

    /* 关机链调用链深（LVGL 全屏刷 + NVS 写 + SD 卸载），统一交给 deep_worker 的内部 12KB 栈执行… */
    if (!deep_worker_call(fake_shutdown_run, (void *)msg)) {
        ESP_LOGE(TAG, "deep_worker unavailable, cannot run shutdown chain");
        __atomic_store_n(&s_shutting_down, false, __ATOMIC_RELEASE);
    }
}

static void fake_shutdown_start(const char *reason)
{
    fake_shutdown_start_msg(reason, NULL);
}

void fake_shutdown_enter(void)
{
    /* 普通关机（睡眠定时器/自动关机策略调用） */
    fake_shutdown_start("auto/regular");
}

void fake_shutdown_wait_power_off(void)
{
    /* 电源键长按关机：兼容旧入口，按"用户意图关机"处理 */
    fake_shutdown_user_off();
}

void fake_shutdown_user_off(void)
{
    /* 用户意图关机（上键长按 / 睡眠定时到点）：
       · 正在充电 → 重启进充电界面，不断电（固件留下继续限充/读电量）；
       · 未充电/读数不可用 → PMU 真断电。 */
    battery_info_t info;
    const bool charging = (battery_read_info(&info) == ESP_OK)
                          && (info.vbus_present || info.charging);
    if (!charging) {
        fake_shutdown_start("user off (not charging)");
        return;
    }
    fake_charge_ui_start("user off while charging");
}

void fake_shutdown_charger_unplugged(void)
{
    /* 充电专用界面拔掉充电器：同一条流程，文案说明原因 */
    fake_shutdown_start_msg("charger unplugged (charge-only boot)",
                            "充电器已断开，正在关机...");
}
