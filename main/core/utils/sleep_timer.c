#include "core/utils/sleep_timer.h"

#include "core/api/pod_audio.h"
#include "core/hardware/rtc.h"
#include "core/storage/config_store.h"
#include "core/utils/power_service.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "sleep_timer";

/* 任务参数：Core1 低优先级后台任务。到点触发伪关机（内部会等待播放停止并关外设），放独立任务里不影响 LVGL/UI 线程… */
#define SLEEP_CHECK_MS   500
#define SLEEP_TASK_STACK 4608
#define SLEEP_TASK_PRIO  4
#define SLEEP_TASK_CORE  1

/* Last 30 seconds: linearly lower the mixer's temporary master gain to zero. */
#define VOL_FADE_MS      30000

/* 清醒感知（NightPlayer 原版机制） */
#define AWARE_ADD_NUM    382        /* 追加系数分子（0.382 = 382/1000） */
#define AWARE_ADD_DEN    1000       /* 追加系数分母 */

/* 当前定时状态：s_minutes=0 表示关闭；s_deadline_us 为绝对到期时刻 */
static volatile uint32_t s_minutes = 0;
static volatile int64_t  s_deadline_us = 0;

/* 守护任务句柄（供重扫前释放内部 RAM 用，见 sleep_timer_release_task） */
static TaskHandle_t s_task = NULL;

/* Q15 temporary master gain; never modify the user's persisted volume. */
#define FADE_UNITY 32768u
static volatile bool s_fade_active = false;
static uint16_t s_last_fade_level = FADE_UNITY;
static volatile bool s_fade_cancelled = false;
static volatile bool    s_restore_requested = false; /* 取消/延长定时后请求恢复 */

/* 倒计时任务：到点调用伪关机（不返回）；最后 30 秒执行音量渐降 */
static void sleep_timer_task(void *arg)
{
    (void)arg;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(SLEEP_CHECK_MS));

        /* 恢复请求：取消/延长定时后由 sleep_timer_set 置位，恢复为渐降前音量（渐降值从不落 NVS，下次开机仍为用户原音量） */
        if (s_restore_requested) {
            s_restore_requested = false;
            if (s_fade_active) {
                s_fade_active = false;
                pod_audio_set_fade(FADE_UNITY);
                s_last_fade_level = FADE_UNITY;
                ESP_LOGI(TAG, "sleep fade restored");
            }
        }

        if (s_minutes == 0) {
            continue;
        }

        int64_t remain_us = s_deadline_us - esp_timer_get_time();
        if (remain_us <= 0) {
            /* S31：真正的关机由 AXP2101 负责（尚未适配），睡眠定时到点改为 "暂停播放 + 息屏"——既停止出声，又避免屏幕整夜亮着 */
            ESP_LOGI(TAG, "sleep timer expired (%u min), pause playback and "
                          "turn screen off", (unsigned)s_minutes);
            s_minutes = 0;

            /* Gate every media stream BEFORE restoring gain: no full-volume burst. */
            pod_audio_pause_all();
            s_fade_active = false;
            pod_audio_set_fade(FADE_UNITY);
            s_last_fade_level = FADE_UNITY;
            power_service_screen_off();

            /* ⚠ 必须跳过下面的渐降段：到点后 remain_us <= 0，若继续用 remain_ms 计算渐降档位… */
            continue;
        }

        if (!s_fade_cancelled && !s_fade_active &&
            remain_us <= (int64_t)VOL_FADE_MS * 1000) {
            s_fade_active = true;
            s_last_fade_level = FADE_UNITY;
        }
        if (s_fade_active) {
            const int64_t window_us = (int64_t)VOL_FADE_MS * 1000;
            uint16_t target = remain_us >= window_us ? FADE_UNITY
                              : (uint16_t)(FADE_UNITY * remain_us / window_us);
            if (target != s_last_fade_level) {
                s_last_fade_level = target;
                pod_audio_set_fade(target);
            }
        }
    }
}

void sleep_timer_init(void)
{
    static bool inited = false;
    if (inited) {
        return;
    }
    BaseType_t ret = xTaskCreatePinnedToCore(sleep_timer_task, "sleep_timer",
                                             SLEEP_TASK_STACK, NULL,
                                             SLEEP_TASK_PRIO, &s_task,
                                             SLEEP_TASK_CORE);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "create sleep timer task failed");
        return;
    }
    inited = true;
    ESP_LOGI(TAG, "sleep timer ready (off by default)");
}

/* 释放守护任务（仅重扫/重启前腾内部 RAM 用，见头文件说明）：删除任务并清空句柄。任务当前可能正在 vTaskDelay 中… */
void sleep_timer_release_task(void)
{
    if (s_task == NULL) {
        return;
    }
    TaskHandle_t h = s_task;
    s_task = NULL;
    vTaskDelete(h);
    pod_audio_set_fade(FADE_UNITY);
    s_fade_active = false;
    s_restore_requested = false;
    ESP_LOGI(TAG, "sleep timer task released (freeing internal RAM for rescan)");
}

/* 当前时刻（RTC 本地墙钟小时）是否落在自动开启的时间段内 */
static bool sleep_range_matches_now(void)
{
    uint8_t start = config_store_get_sleep_range_start_hour();
    uint8_t end   = config_store_get_sleep_range_end_hour();
    if (start == end || start > 23 || end > 23) {
        return false;
    }
    rtc_time_t t;
    if (!rtc_is_ready() || rtc_get_time(&t) != ESP_OK || !rtc_time_is_sane(&t)) {
        ESP_LOGW(TAG, "sleep range: RTC unavailable, skip auto start");
        return false;
    }
    bool in = (start < end) ? (t.hour >= start && t.hour < end)
                            : (t.hour >= start || t.hour < end);
    ESP_LOGI(TAG, "sleep range: now %02u:xx, window %02u -> %02u, %s",
             (unsigned)t.hour, (unsigned)start, (unsigned)end,
             in ? "inside" : "outside");
    return in;
}

/* 开机默认应自动开启的分钟数（纯查询，无副作用） */
uint32_t sleep_timer_boot_autostart_min(void)
{
    config_store_sleep_auto_t mode = config_store_get_sleep_auto_mode();
    if (mode == CONFIG_STORE_SLEEP_AUTO_OFF) {
        return 0;                        /* 总是关闭：开机不自动开启 */
    }
    if (mode == CONFIG_STORE_SLEEP_AUTO_RANGE && !sleep_range_matches_now()) {
        return 0;                        /* 按时间段：当前不在时间段内 */
    }
    uint32_t minutes = config_store_get_sleep_default_min();
    if (minutes == 0) {
        return 0;                        /* 默认时长为 0：不自动开启 */
    }
    return minutes;
}

void sleep_timer_set(uint32_t minutes)
{
    s_fade_cancelled = false;
    if (minutes == 0) {
        s_minutes = 0;
        ESP_LOGI(TAG, "sleep timer cancelled");
    } else {
        s_minutes = minutes;
        s_deadline_us = esp_timer_get_time() + (int64_t)minutes * 60 * 1000000LL;
        ESP_LOGI(TAG, "sleep timer set: %u min", (unsigned)minutes);
    }
    /* Always request restoration: the worker may be entering a fade concurrently. */
    s_restore_requested = true;
}

uint32_t sleep_timer_get_minutes(void)
{
    return s_minutes;
}

uint32_t sleep_timer_get_remaining_s(void)
{
    if (s_minutes == 0) {
        return 0;
    }
    int64_t remain = s_deadline_us - esp_timer_get_time();
    if (remain <= 0) {
        return 0;   /* 已到点（任务即将触发关机），UI 显示 0 即可 */
    }
    /* 向上取整到秒，避免显示 14:00 时实际只剩 13:59.9 的误导 */
    return (uint32_t)((remain + 999999) / 1000000);
}

bool sleep_timer_is_active(void)
{
    return s_minutes > 0;
}

bool sleep_timer_fade_is_active(void)
{
    return s_fade_active;
}

void sleep_timer_fade_cancel(void)
{
    if (s_fade_active) {
        s_fade_cancelled = true; /* do not immediately re-enter the same fade window */
        s_restore_requested = true;
        ESP_LOGI(TAG, "sleep fade cancelled (user override)");
    }
}

/* 清醒感知：用户动作（切歌/播放控制/点歌等）触发睡眠定时加时 */
void sleep_timer_note_activity(void)
{
    if (s_minutes == 0) {
        return;                              /* 未开启定时 */
    }
    if (!config_store_get_sleep_awake()) {
        return;                              /* 清醒感知关闭 */
    }
    int64_t now = esp_timer_get_time();

    /* 触发前的剩余时间（旧的到期时刻 - 现在），用于计算追加量与日志对比 */
    int64_t old_remain_us = s_deadline_us - now;
    if (old_remain_us < 0) {
        old_remain_us = 0;                   /* 兜底：不为负 */
    }

    /* 追加量 =(总时长 - 当前剩余) × 0.382（整数运算，避免浮点） */
    int64_t total_us = (int64_t)s_minutes * 60 * 1000000LL;
    int64_t add_us   = (total_us - old_remain_us)
                       * AWARE_ADD_NUM / AWARE_ADD_DEN;
    if (add_us < 0) {
        add_us = 0;
    }
    int64_t remain_us = old_remain_us + add_us;

    s_deadline_us = now + remain_us;
    /* 保留 1 位小数：整数秒取整会把 <1s 的增量显示成 0，误导排查 */
    ESP_LOGI(TAG, "sleep aware: remaining %.1f s -> %.1f s (adds %.1f s, "
                  "total %u min)",
             (double)(old_remain_us / 100000) / 10.0,
             (double)(remain_us / 100000) / 10.0,
             (double)(add_us / 100000) / 10.0,
             (unsigned)s_minutes);

    /* 加时后剩余回到渐降窗口之外：若正在渐降，请求任务恢复渐降前音量 */
    if (remain_us > (int64_t)VOL_FADE_MS * 1000 && s_fade_active) {
        s_restore_requested = true;
        ESP_LOGI(TAG, "sleep aware: remain > fade window, restore volume");
    }
}
