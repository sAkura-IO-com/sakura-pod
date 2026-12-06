/**
 * @file pod_power.c
 * @brief 电源/电池统一接口实现
 */
#include "core/api/pod_power.h"

#include "core/hardware/power/axp2101.h"
#include "core/hardware/power/battery.h"
#include "core/storage/config_store.h"
#include "core/utils/power_service.h"
#include "core/utils/sleep_timer.h"
#include "core/utils/task_psram.h"

#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "pod_power";

#define POD_POWER_POLL_MS 5000
#define POD_POWER_MAX_SUBS 4

typedef struct {
    void (*cb)(const pod_battery_t *info, void *ctx);
    void *ctx;
} sub_t;

static bool s_inited;
static pod_battery_t s_info;
static SemaphoreHandle_t s_lock;
static sub_t s_subs[POD_POWER_MAX_SUBS];
static uint8_t s_sub_count;

static void sample_now(void)
{
    battery_info_t info;
    memset(&info, 0, sizeof(info));
    if (battery_read_info(&info) != ESP_OK) {
        return;
    }
    pod_battery_t snap = {
        .percent = info.percent,
        .vbat_mv = info.vbat_mv,
        .charging = info.charging,
        .vbus = info.vbus_present,
        .present = info.battery_present,
    };
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
    s_info = snap;
    uint8_t nsubs = s_sub_count;
    sub_t subs[POD_POWER_MAX_SUBS];
    for (uint8_t i = 0; i < nsubs; i++) {
        subs[i] = s_subs[i];
    }
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
    for (uint8_t i = 0; i < nsubs; i++) {
        if (subs[i].cb != NULL) {
            subs[i].cb(&snap, subs[i].ctx);
        }
    }
}

static void power_task(void *arg)
{
    (void)arg;
    for (;;) {
        sample_now();
        battery_health_protection_tick();
        vTaskDelay(pdMS_TO_TICKS(POD_POWER_POLL_MS));
    }
}

esp_err_t pod_power_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }
    battery_init();
    battery_set_health_protection(config_store_get_batt_care());
    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutex();
    }
    s_info.percent = 0xFF;
    s_inited = true;
    sample_now();

    if (task_create_psram_stack(power_task, "pod_power", 4096, NULL, 4,
                                NULL, 0) != pdPASS) {
        ESP_LOGE(TAG, "create pod_power task failed");
    }
    ESP_LOGI(TAG, "power service ready (battery %s)",
             battery_is_available() ? "available" : "unavailable");
    return battery_is_available() ? ESP_OK : ESP_ERR_NOT_FOUND;
}

bool pod_power_battery(pod_battery_t *out)
{
    if (!s_inited || !battery_is_available()) {
        if (out != NULL) {
            out->percent = 0xFF;
        }
        return false;
    }
    if (out != NULL) {
        if (s_lock != NULL) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
        }
        *out = s_info;
        if (s_lock != NULL) {
            xSemaphoreGive(s_lock);
        }
    }
    return true;
}

void pod_power_subscribe(void (*cb)(const pod_battery_t *info, void *ctx),
                         void *ctx)
{
    if (cb == NULL) {
        return;
    }
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
    if (s_sub_count < POD_POWER_MAX_SUBS) {
        s_subs[s_sub_count].cb = cb;
        s_subs[s_sub_count].ctx = ctx;
        s_sub_count++;
    }
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
}

esp_err_t pod_power_off(void)
{
    ESP_LOGW(TAG, "power off requested");
    return axp2101_power_off();
}

void pod_power_screen_off(void)
{
    power_service_screen_off();
}

void pod_power_screen_on(void)
{
    power_service_screen_on();
}

bool pod_power_screen_is_off(void)
{
    return power_service_is_screen_off();
}

void pod_power_set_auto_off_s(uint32_t seconds)
{
    config_store_set_screen_off_s(seconds);
}

uint32_t pod_power_get_auto_off_s(void)
{
    return config_store_get_screen_off_s();
}

void pod_power_set_sleep_min(uint32_t minutes)
{
    sleep_timer_set(minutes);
}

uint32_t pod_power_get_sleep_min(void)
{
    return sleep_timer_get_minutes();
}

void pod_power_set_blind_op(bool on)
{
    config_store_set_blind_op(on);
}

bool pod_power_get_blind_op(void)
{
    return config_store_get_blind_op();
}

esp_err_t pod_power_set_batt_care(bool on)
{
    config_store_set_batt_care(on);
    return battery_set_health_protection(on);
}

bool pod_power_get_batt_care(void)
{
    return config_store_get_batt_care();
}
