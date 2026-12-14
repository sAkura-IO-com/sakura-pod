#include "core/utils/key_handler.h"

#include "core/hardware/power/button_service.h"
#include "core/hardware/uext/uext_screen.h"
#include "danmaku.h"
#include "core/storage/config_store.h"
#include "core/api/pod_audio.h"
#include "core/api/pod_fido.h"
#include "core/ui/lvgl_port.h"
#include "core/ui/ui_status_bar.h"
#include "core/utils/fake_shutdown.h"
#include "core/utils/power_service.h"
#include "core/utils/sleep_timer.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "key_handler";

/* 开机/唤醒后的按键保护窗口（ms）：AXP2101 开机瞬间可能带着按键残留，同时避免"刚开机就触发长按关机"的循环 */
#define DEEP_SLEEP_IGNORE_MS  1200

/* 音量按键步进（单位：档，音量范围 0~30） */
#define VOL_STEP_SHORT      1
#define VOL_STEP_LONG_DOWN  10

/* 上键（电源键）长按阈值（ms）：关机判定时间减半，仍保留去抖与开机保护。 */
#define KEY_UP_LONG_PRESS_ON_MS   600
#define KEY_UP_LONG_PRESS_OFF_MS  450

/* 上键长按阈值随屏幕状态变化：由 button_service 在按下沿调用一次取定 */
static uint32_t up_long_press_ms_provider(void)
{
    return power_service_is_screen_off() ? KEY_UP_LONG_PRESS_OFF_MS
                                         : KEY_UP_LONG_PRESS_ON_MS;
}

/* System master volume applies to either sink; preserve immediate key-setting persistence. */
static void key_adjust_volume(int8_t delta)
{
    sleep_timer_fade_cancel();
    int32_t vol = (int32_t)pod_audio_volume() + delta;
    if (vol < 0) {
        vol = 0;
    }
    if (vol > POD_AUDIO_VOLUME_MAX) {
        vol = POD_AUDIO_VOLUME_MAX;
    }
    pod_audio_set_volume((uint8_t)vol);
    config_store_set_volume((uint8_t)vol);   /* 按键调节立即落盘 */
    if (!power_service_is_screen_off() && lvgl_port_lock(100)) {
        ui_status_bar_flash_volume((uint8_t)vol);
        lvgl_port_unlock();
    }
    ESP_LOGI(TAG, "volume level -> %d", (int)vol);
}

/* 按键事件回调（button_service 任务上下文）：恢复 S3 时代的两套映射 上键=PMU 电源键，下键=GPIO61… */
static void on_button_event(button_event_t event, void *ctx)
{
    (void)ctx;

    /* 防残留：刚开机 1.2 秒内忽略按键事件（长按开机后未及时松手） */
    if (esp_timer_get_time() < (int64_t)DEEP_SLEEP_IGNORE_MS * 1000) {
        ESP_LOGI(TAG, "button event %d ignored within %d ms after boot",
                 (int)event, DEEP_SLEEP_IGNORE_MS);
        return;
    }

    /* 任何按键事件都算一次用户活动（刷新自动息屏计时） */
    power_service_note_activity();

    /* TH08 弹幕游戏独占屏幕期间：按键交给游戏（暂停/炸弹/退出）。 */
    if (danmaku_session_is_active()) {
        if (danmaku_session_button_event(event)) return;
    }

    /* 副屏 App 独占屏幕期间：上键 = 退出副屏，屏蔽长按关机与双键息屏，
       下键继续按音量映射走。 */
    if (uext_screen_is_active()) {
        switch (event) {
        case BUTTON_EVENT_UP_SHORT:
            ESP_LOGI(TAG, "UP key: leave secondary screen");
            uext_screen_request_stop();
            return;
        case BUTTON_EVENT_UP_LONG:
        case BUTTON_EVENT_BOTH:
            return;
        default:
            break; /* DOWN_SHORT / DOWN_LONG 继续调音量 */
        }
    }

    const bool sleeping = power_service_is_screen_off();
    switch (event) {
    case BUTTON_EVENT_UP_SHORT:
        if (sleeping) {
            /* 息屏：播放/暂停（黑屏盲操作，不亮屏） */
            pod_audio_media_command(AUDIO_COMMAND_TOGGLE);
            sleep_timer_note_activity();
        } else {
            /* 亮屏：音量 +1 */
            key_adjust_volume(VOL_STEP_SHORT);
        }
        break;
    case BUTTON_EVENT_DOWN_SHORT:
        /* 密钥页在前台且有 UP 请求时：下键作为确认键 */
        if (!sleeping && pod_fido_up_pending()) {
            pod_fido_confirm();
            break;
        }
        if (sleeping) {
            /* 息屏：下一曲 */
            pod_audio_media_command(AUDIO_COMMAND_NEXT);
            sleep_timer_note_activity();
        } else {
            /* 亮屏：音量 -1 */
            key_adjust_volume(-VOL_STEP_SHORT);
        }
        break;
    case BUTTON_EVENT_UP_LONG:
        /* 上键长按：用户意图关机。插着充电器时进充电界面待机（继续限充），
           否则 PMU 真断电；fake_shutdown 在息屏时会先亮屏显示提示。 */
        ESP_LOGW(TAG, "UP key long press: user shutdown");
        fake_shutdown_user_off();
        break;
    case BUTTON_EVENT_DOWN_LONG:
        if (sleeping) {
            /* 息屏：上一曲 */
            pod_audio_media_command(AUDIO_COMMAND_PREVIOUS);
            sleep_timer_note_activity();
        } else {
            /* 亮屏：音量一次性 -10 */
            key_adjust_volume(-VOL_STEP_LONG_DOWN);
        }
        break;
    case BUTTON_EVENT_BOTH:
        /* 双键同时按下：息屏/亮屏切换 */
        power_service_screen_toggle();
        break;
    default:
        break;
    }
}

void key_handler_init(void)
{
    button_service_register_cb(on_button_event, NULL);
    /* 上键长按阈值随屏幕状态变化：息屏 450ms / 亮屏 600ms。 */
    button_service_set_up_long_press_provider(up_long_press_ms_provider);
    ESP_LOGI(TAG, "key handler ready: "
                  "screen on [UP=vol+1, DOWN=vol-1, DOWN long=vol-10, "
                  "UP long=shutdown, both=screen off]; "
                  "screen off [UP=play/pause, DOWN=next, DOWN long=prev, "
                  "UP long=shutdown, both=screen on]");
}
