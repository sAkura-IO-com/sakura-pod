/**
 * @file pod_fido.c
 * @brief Pico Keys / FIDO 密钥应用统一接口实现
 *
 * 桥接嵌入的 Picokeys 栈：
 *  - pod_fido_start()  -> picokeys_start()（picokeys 已拆分为独立入口）
 *  - UP 状态           -> is_req_button_pending()
 *  - 用户确认          -> touch_accept_button = true（pico 的 button 轮询会消费）
 *  - LED 语义          -> led_get_mode() 映射到 pod_fido_led_mode_t
 *
 * 不直接依赖 UI/LVGL，保持 ui -> api 的单向依赖。
 */
#include "core/api/pod_fido.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdbool.h>
#include <stdint.h>

/* pico-keys / fido 公共头 */
#include "picokeys.h"
#include "button.h"
#include "led/led.h"

static const char *TAG = "pod_fido";

static bool s_started = false;

int pod_fido_start(void)
{
    if (s_started) {
        return 0;
    }
    /* picokeys_start() 完成 USB(OTG)/flash 文件系统/内部任务的全部初始化。
     * 它会以 PICO_FIDO 的 part0 分区做密钥持久化，不触碰 SD。 */
    int ret = picokeys_start();
    if (ret != 0) {
        ESP_LOGE(TAG, "picokeys_start failed: %d", ret);
        return ret;
    }
    s_started = true;
    ESP_LOGI(TAG, "FIDO stack started");
    return 0;
}

bool pod_fido_is_started(void)
{
    return s_started;
}

int pod_fido_restart(void)
{
    if (!s_started) {
        return -1;
    }
    /* picokeys_restart() force-stops the (possibly wedged) card worker and
     * resets all HID/CCID/APDU/button session state, then soft
     * USB-disconnects/reconnects so the host re-enumerates and re-sends
     * CTAPHID_INIT -- the same path as a fresh plug-in. The one-time boot init
     * (PSA, flash mmap, tinyusb driver, core0 loop) is left intact; persisted
     * keys in part0 are untouched. Safe to call from any normal task. */
    int ret = picokeys_restart();
    if (ret != 0) {
        ESP_LOGE(TAG, "picokeys_restart failed: %d", ret);
        return ret;
    }
    ESP_LOGW(TAG, "FIDO stack restarted");
    return 0;
}

bool pod_fido_up_pending(void)
{
    return s_started && is_req_button_pending();
}

void pod_fido_confirm(void)
{
    /* pico 的 button_task() 在 pending 时轮询 touch_accept_button；
     * 置位即视为用户点了“确认”。 */
    touch_accept_button = true;
    /* 兼容走弱引用回调实现（若宿主注册了 button_pressed_cb）。 */
    if (button_pressed_cb) {
        button_pressed_cb(0);
    }
}

pod_fido_led_mode_t pod_fido_led_mode(void)
{
    if (!s_started) {
        return POD_FIDO_LED_IDLE;
    }
    uint32_t m = led_get_mode();
    if (m == MODE_PROCESSING) {
        return POD_FIDO_LED_PROCESSING;
    }
    if (m == MODE_MOUNTED) {
        return POD_FIDO_LED_MOUNTED;
    }
    if (m == MODE_SUSPENDED) {
        return POD_FIDO_LED_SUSPENDED;
    }
    return POD_FIDO_LED_IDLE;
}
