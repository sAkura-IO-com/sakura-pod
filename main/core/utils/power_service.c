#include "core/utils/power_service.h"

#include <assert.h>
#include <stdatomic.h>

#include "core/hardware/power/battery.h"
#include "core/hardware/display.h"
#include "core/storage/config_store.h"
#include "core/api/pod_audio.h"
#include "core/ui/ui_gesture.h"
#include "core/ui/lvgl_port.h"
#include "core/utils/blind_op.h"
#include "core/utils/deep_worker.h"
#include "core/utils/fake_shutdown.h"
#include "core/utils/task_psram.h"

#include "esp_private/esp_clk.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "power_service";

/* 后台守护任务检查周期（ms）：1 秒粒度足够（自动息屏超时配置最小档 15 秒，低电关机与暂停关机按秒累计） */
#define POWER_SVC_CHECK_MS  1000

/* 守护任务参数：Core1 低优先级后台任务，每秒醒来一次，几乎不占 CPU */
#define POWER_SVC_TASK_STACK (3 * 1024)
#define POWER_SVC_TASK_PRIO  1
#define POWER_SVC_TASK_CORE  1

/* 亮屏 320MHz；息屏闲置 80MHz；息屏播放 160MHz（解码/混音需要
   一倍余量，80MHz 下 FLAC 48kHz 会欠载卡顿）。 */
#define PM_CPU_FREQ_ON_MHZ    320
#define PM_CPU_FREQ_OFF_MHZ   80
#define PM_CPU_FREQ_AUDIO_MHZ 160

/* 低电自动关机：电量 < 5% 且未充电持续 60s → PMU 真断电。 */
#define LOW_BAT_SHUTDOWN_PERCENT  5
#define LOW_BAT_SHUTDOWN_SEC      60

/* 息屏且不在播放 → 超时自动关机（分钟；0=关闭；充电中不触发）。 */
#ifndef CONFIG_POD_PAUSE_AUTO_SHUTDOWN_MIN
#define CONFIG_POD_PAUSE_AUTO_SHUTDOWN_MIN 10
#endif
#define PAUSE_SHUTDOWN_MIN  CONFIG_POD_PAUSE_AUTO_SHUTDOWN_MIN

static uint32_t s_low_bat_sec;
static bool s_prev_paused;
static int64_t s_pause_start_us;

/* S31 平台说明：S3 时代的"暂停超时自动伪关机"与"低电压自动伪关机"两条策略都依赖 deep sleep 伪关机… */

/* 息屏状态与状态切换互斥锁：screen_off/screen_on 可能来自不同任务（按键任务/守护任务）… */
static atomic_bool s_screen_off;
static atomic_bool s_audio_active;
static SemaphoreHandle_t s_mux = NULL;
static SemaphoreHandle_t s_pm_mux;
static int s_configured_mhz;

/* 最近一次用户活动时刻（esp_timer，us）：按键/触摸时刷新；守护任务读取… */
static portMUX_TYPE s_act_mux = portMUX_INITIALIZER_UNLOCKED;
static int64_t s_last_activity_us = 0;

/* "保持亮屏"抑制标志（网络对时等长流程）：true 时跳过无操作自动息屏检查 */
static atomic_bool s_hold_awake = false;

static int64_t get_last_activity_us(void)
{
    portENTER_CRITICAL(&s_act_mux);
    int64_t t = s_last_activity_us;
    portEXIT_CRITICAL(&s_act_mux);
    return t;
}

static void set_last_activity_us(int64_t t)
{
    portENTER_CRITICAL(&s_act_mux);
    s_last_activity_us = t;
    portEXIT_CRITICAL(&s_act_mux);
}

static int screen_off_frequency(void)
{
    return atomic_load(&s_audio_active) ? PM_CPU_FREQ_AUDIO_MHZ : PM_CPU_FREQ_OFF_MHZ;
}

static esp_err_t power_service_set_cpu_freq(int mhz)
{
    xSemaphoreTake(s_pm_mux, portMAX_DELAY);
    int requested_mhz = mhz;
    if (mhz == PM_CPU_FREQ_OFF_MHZ) mhz = screen_off_frequency();
    if (s_configured_mhz == mhz) {
        xSemaphoreGive(s_pm_mux);
        return ESP_OK;
    }
    int previous_mhz = s_configured_mhz;
    const esp_pm_config_t pm_cfg = {
        .max_freq_mhz = mhz,
        .min_freq_mhz = mhz,
        .light_sleep_enable = false,
    };
    esp_err_t result = esp_pm_configure(&pm_cfg);
    if (result == ESP_OK) s_configured_mhz = mhz;
    int actual_mhz = (int)(esp_clk_cpu_freq() / 1000000);
    ESP_LOGI(TAG, "cpu freq: request=%d resolved=%d previous=%d result=%s actual=%d "
                  "screen_off=%d audio=%d task=%s",
             requested_mhz, mhz, previous_mhz, esp_err_to_name(result), actual_mhz,
             (int)s_screen_off, (int)atomic_load(&s_audio_active), pcTaskGetName(NULL));
    xSemaphoreGive(s_pm_mux);
    return result;
}

void power_service_set_audio_active(bool active)
{
    bool previous = atomic_exchange(&s_audio_active, active);
    if (previous != active) {
        ESP_LOGI(TAG, "audio active %d -> %d (screen_off=%d)",
                 (int)previous, (int)active, (int)s_screen_off);
    }
    if (s_pm_mux) {
        power_service_set_cpu_freq(s_screen_off ? PM_CPU_FREQ_OFF_MHZ : PM_CPU_FREQ_ON_MHZ);
    }
}

/* 触摸活动回调（LVGL 任务上下文，已持锁）：按下即视为一次用户活动 */
static void power_service_touch_cb(bool pressed, uint16_t tx, uint16_t ty, void *user_ctx)
{
    (void)tx;
    (void)ty;
    (void)user_ctx;
    if (pressed) {
        power_service_note_activity();
    }
}

/* ------------------------------------------------------------------ */

static bool power_service_is_playing(void)
{
    pod_audio_status_t st;
    pod_audio_status(&st);
    return st.playing;
}

static void power_service_check_low_battery(void)
{
    battery_info_t info;
    const bool low = (battery_read_info(&info) == ESP_OK)
                     && info.available && info.percent != 0xFF
                     && info.percent < LOW_BAT_SHUTDOWN_PERCENT
                     && !info.vbus_present && !info.charging;
    if (!low) {
        s_low_bat_sec = 0;
        return;
    }
    if (++s_low_bat_sec >= LOW_BAT_SHUTDOWN_SEC) {
        ESP_LOGW(TAG, "battery %u%% and not charging for %u s, shutting down",
                 (unsigned)info.percent, (unsigned)s_low_bat_sec);
        s_low_bat_sec = 0;
        fake_shutdown_enter();
    }
}

static void power_service_check_pause_shutdown(void)
{
#if PAUSE_SHUTDOWN_MIN > 0
    battery_info_t info;
    const bool charging = (battery_read_info(&info) == ESP_OK)
                          && (info.vbus_present || info.charging);
    if (!s_screen_off || charging || power_service_is_playing()) {
        s_prev_paused = false;
        return;
    }
    if (!s_prev_paused) {
        s_prev_paused = true;
        s_pause_start_us = esp_timer_get_time();
        ESP_LOGI(TAG, "screen off & not playing: auto shutdown in %d min",
                 PAUSE_SHUTDOWN_MIN);
        return;
    }
    if (esp_timer_get_time() - s_pause_start_us
            >= (int64_t)PAUSE_SHUTDOWN_MIN * 60 * 1000000LL) {
        ESP_LOGW(TAG, "screen off & not playing for %d min, shutting down",
                 PAUSE_SHUTDOWN_MIN);
        s_prev_paused = false;
        fake_shutdown_enter();
    }
#endif
}

/* 守护任务：亮屏且距最近活动超过配置时长 → 自动息屏；
   另含低电自动关机与"息屏且不在播放"超时关机。 */
static void power_service_task(void *arg)
{
    (void)arg;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(POWER_SVC_CHECK_MS));

        /* 电池健康保护（4.1V 软件限充）：每秒检查一次；保护关闭时几乎零开销 */
        battery_health_protection_tick();
        power_service_check_low_battery();
        power_service_check_pause_shutdown();

        if (s_screen_off && !lvgl_port_is_suspended()) {
            /* 极罕见超时回滚期间保持高频 */
        } else if (s_screen_off) {
            const int actual_mhz = (int)(esp_clk_cpu_freq() / 1000000);
            const int target_mhz = screen_off_frequency();
            if (actual_mhz != target_mhz) {
                ESP_LOGW(TAG, "screen off CPU=%d MHz, audio-aware target=%d MHz",
                         actual_mhz, target_mhz);
                power_service_set_cpu_freq(PM_CPU_FREQ_OFF_MHZ);
            }
        }

        /* 息屏超时：仅亮屏时检查（息屏期间只允许按键唤醒）；被 hold_awake 抑制时（网络对时/长流程）跳过，避免进度界面中途黑屏 */
        if (!s_screen_off && !atomic_load(&s_hold_awake)) {
            uint32_t timeout_s = config_store_get_screen_off_s();
            if (timeout_s != 0
                    && esp_timer_get_time() - get_last_activity_us()
                       >= (int64_t)timeout_s * 1000000LL) {
                ESP_LOGI(TAG, "no activity for %u s, auto screen off",
                         (unsigned)timeout_s);
                power_service_screen_off();
            }
        }
    }
}

void power_service_init(void)
{
    static bool inited = false;
    if (inited) {
        return;
    }

    s_pm_mux = xSemaphoreCreateMutex();
    assert(s_pm_mux);

    /* 1. 初始固定 320MHz（亮屏状态） */
    if (power_service_set_cpu_freq(PM_CPU_FREQ_ON_MHZ) != ESP_OK) {
        ESP_LOGW(TAG, "esp_pm_configure failed (CONFIG_PM_ENABLE off?), freq fixed at boot value");
    } else {
        ESP_LOGI(TAG, "esp_pm ready: screen on=%d MHz, screen off=%d MHz",
                 PM_CPU_FREQ_ON_MHZ, PM_CPU_FREQ_OFF_MHZ);
    }

    /* 2. 状态互斥锁 */
    s_mux = xSemaphoreCreateMutex();
    assert(s_mux);

    /* 3. 活动计时基准：从初始化时刻起算（开机后无操作超时从此刻开始） */
    set_last_activity_us(esp_timer_get_time());

    /* 4. 订阅触摸活动：按下算一次活动（复用 LVGL indev 轮询，无额外轮询） */
    lvgl_port_register_touch_cb(power_service_touch_cb, NULL);

    /* 5. 守护任务（自动息屏） */
    if (task_create_psram_stack(power_service_task, "power_svc",
                                POWER_SVC_TASK_STACK, NULL,
                                POWER_SVC_TASK_PRIO, NULL,
                                POWER_SVC_TASK_CORE) != pdPASS) {
        ESP_LOGE(TAG, "create power service task failed (internal free=%u, "
                      "spiram free=%u, stack=%u)",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                 (unsigned)POWER_SVC_TASK_STACK);
    }

    inited = true;
    ESP_LOGI(TAG, "power service ready (auto screen off after %u s)",
             (unsigned)config_store_get_screen_off_s());
}

/* 息屏/亮屏"重活"（由 deep_worker 大栈任务执行） */

/* 息屏重活：持 LVGL 锁完成 AMOLED 休眠并挂起 LVGL → 固定 80MHz */
static void power_service_do_screen_off(void *arg)
{
    /* 0. 息屏前把"延迟落盘"的亮度/音量写进 NVS：LVGL 任务马上要被挂起… */
    if (arg != NULL) {
        config_store_flush_pending(true);
    }

    /* 1. AMOLED 休眠并立即挂起 LVGL：持锁期间完成，消灭解锁后被 LVGL 重刷的间隙 */
    if (lvgl_port_lock(1000)) {
        display_sleep_enter();
        lvgl_port_suspend();
        lvgl_port_unlock();
    } else {
        ESP_LOGE(TAG, "screen off: LVGL lock timeout, refuse screen off");
        return;
    }

    if (!lvgl_port_is_suspended()) {
        return;
    }

    int off_mhz = screen_off_frequency();
    if (power_service_set_cpu_freq(off_mhz) != ESP_OK) {
        ESP_LOGW(TAG, "esp_pm_configure(%dMHz) failed, freq unchanged", off_mhz);
    }

    ESP_LOGI(TAG, "screen off: AMOLED sleep in, LVGL suspended, CPU %d MHz "
                  "(actual %d MHz, audio=%d)",
             off_mhz,
             (int)(esp_clk_cpu_freq() / 1000000), (int)atomic_load(&s_audio_active));

    /* 4. 盲操模式：只有 LVGL 确实挂起时才启动独立触摸轮询 */
    if (config_store_get_blind_op()) {
        blind_op_start();
    }
}

/* 亮屏重活：320MHz → 持锁唤醒 AMOLED + 重刷 + 恢复亮度 → resume LVGL */
static void power_service_do_screen_on(void *arg)
{
    /* 0. 先停盲操任务（等手指释放握手），再恢复 LVGL：防首读残留按压幽灵点击 */
    blind_op_stop();

    /* 1. 恢复 CPU 频率 320MHz（先升频再恢复显示，避免显示恢复瞬间系统还在低频） */
    if (power_service_set_cpu_freq(PM_CPU_FREQ_ON_MHZ) != ESP_OK) {
        ESP_LOGW(TAG, "esp_pm_configure(320MHz) failed, freq unchanged");
    }

    /* 2. 唤醒 AMOLED 并恢复显示；仅 deep_worker 大栈执行同步 lv_refr_now，兜底路径交由 LVGL 任务首帧重绘 */
    if (lvgl_port_lock(1000)) {
        ui_gesture_force_finish();
        if (pod_audio_ready()) {
            config_store_set_volume_deferred(pod_audio_volume());
        }
        display_sleep_exit();
        lv_obj_invalidate(lv_scr_act());
        if (arg != NULL) {
            lv_refr_now(NULL);
        }
        display_set_brightness(config_store_get_brightness());
        lvgl_port_unlock();
    } else {
        ESP_LOGE(TAG, "screen on: LVGL lock timeout, display stays asleep");
        power_service_set_cpu_freq(PM_CPU_FREQ_OFF_MHZ);
        return;
    }

    /* 3. 恢复 LVGL 任务与 tick */
    lvgl_port_resume();

    /* 4. 落盘盲操期间的 deferred 音量：仅 deep_worker 大栈路径 */
    if (arg != NULL) {
        config_store_flush_pending(true);
    }

    ESP_LOGI(TAG, "screen on: LVGL resumed, brightness %u restored, CPU fixed %d MHz "
                  "(actual %d MHz, audio=%d)",
             (unsigned)config_store_get_brightness(), PM_CPU_FREQ_ON_MHZ,
             (int)(esp_clk_cpu_freq() / 1000000), (int)atomic_load(&s_audio_active));
}

void power_service_screen_off(void)
{
    if (s_mux == NULL || xSemaphoreTake(s_mux, portMAX_DELAY) != pdTRUE) {
        return;
    }
    if (s_screen_off) {
        xSemaphoreGive(s_mux);
        return;
    }
    s_screen_off = true;

    /* 状态机翻转后，把深链投递给 deep_worker 大栈任务执行并等待完成 */
    if (!deep_worker_call(power_service_do_screen_off, (void *)1)) {
        power_service_do_screen_off(NULL);
    }
    if (!lvgl_port_is_suspended()) {
        s_screen_off = false;
        power_service_set_cpu_freq(PM_CPU_FREQ_ON_MHZ);
        ESP_LOGE(TAG, "screen off incomplete, keep screen ON");
    }
    xSemaphoreGive(s_mux);
}

void power_service_screen_on(void)
{
    if (s_mux == NULL || xSemaphoreTake(s_mux, portMAX_DELAY) != pdTRUE) {
        return;
    }
    if (!s_screen_off) {
        xSemaphoreGive(s_mux);
        return;
    }
    s_screen_off = false;

    if (!deep_worker_call(power_service_do_screen_on, (void *)1)) {
        power_service_do_screen_on(NULL);
    }

    if (lvgl_port_is_suspended() && !s_screen_off) {
        s_screen_off = true;
        power_service_set_cpu_freq(PM_CPU_FREQ_OFF_MHZ);
        ESP_LOGE(TAG, "screen on incomplete, keep screen OFF + CPU %d MHz for retry",
                 screen_off_frequency());
    }

    /* 重置活动计时：刚亮屏，避免立刻再次自动息屏 */
    set_last_activity_us(esp_timer_get_time());

    xSemaphoreGive(s_mux);
}

void power_service_screen_toggle(void)
{
    if (s_screen_off) {
        power_service_screen_on();
    } else {
        power_service_screen_off();
    }
}

bool power_service_is_screen_off(void)
{
    return s_screen_off;
}

void power_service_note_activity(void)
{
    set_last_activity_us(esp_timer_get_time());
}

void power_service_set_hold_awake(bool hold)
{
    if (hold) {
        /* 置位时同时刷新计时基准：否则守护任务下次醒来仍按旧时间判超时 */
        set_last_activity_us(esp_timer_get_time());
    }
    atomic_store(&s_hold_awake, hold);
}

uint32_t power_service_get_idle_sec(void)
{
    int64_t idle_us = esp_timer_get_time() - get_last_activity_us();
    if (idle_us < 0) {
        idle_us = 0;
    }
    return (uint32_t)(idle_us / 1000000);
}
