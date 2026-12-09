/**
 * @file uext_screen.c
 * @brief 副屏 App 会话实现
 */
#include "core/hardware/uext/uext_screen.h"

#include <stdatomic.h>

#include "core/hardware/uext/uext_lcd.h"
#include "core/hardware/uext/uext_usb.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "uext_screen";

static atomic_bool s_active;
static atomic_bool s_stop;

bool uext_screen_is_active(void)
{
    return atomic_load(&s_active);
}

void uext_screen_request_stop(void)
{
    if (atomic_load(&s_active)) {
        atomic_store(&s_stop, true);
        ESP_LOGI(TAG, "stop requested");
    }
}

esp_err_t uext_screen_run(void)
{
    if (atomic_exchange(&s_active, true)) {
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&s_stop, false);

    esp_err_t err = uext_lcd_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "lcd init failed: %s", esp_err_to_name(err));
        goto out;
    }
    err = uext_usb_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "usb start failed: %s", esp_err_to_name(err));
        uext_lcd_deinit();
        goto out;
    }
    ESP_LOGI(TAG, "secondary screen running; press UP to exit");

    while (!atomic_load(&s_stop)) {
        uext_frame_t *f = uext_usb_take_frame(100);
        if (f == NULL) {
            continue;
        }
        uext_lcd_show_jpeg(f->data, f->info.total, f->info.width, f->info.height);
        uext_usb_release_frame(f);
    }

    ESP_LOGI(TAG, "secondary screen stopping");
    uext_usb_stop();
    uext_lcd_deinit();

out:
    atomic_store(&s_active, false);
    return err;
}
