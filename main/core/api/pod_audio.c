/**
 * @file pod_audio.c
 * @brief 声音统一接口实现（懒加载 + 串行化）
 */
#include "core/api/pod_audio.h"

#include "core/hardware/audio/audio.h"
#include "core/hardware/audio/mp3_player.h"
#include "core/player/player_controller.h"
#include "core/storage/config_store.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "pod_audio";

static bool s_inited;
static bool s_attempted;
static esp_err_t s_init_err;
static SemaphoreHandle_t s_mux;
static portMUX_TYPE s_guard = portMUX_INITIALIZER_UNLOCKED;

static void ensure_mux(void)
{
    if (s_mux != NULL) {
        return;
    }
    portENTER_CRITICAL(&s_guard);
    if (s_mux == NULL) {
        s_mux = xSemaphoreCreateMutex();
    }
    portEXIT_CRITICAL(&s_guard);
}

static esp_err_t ensure_init(void)
{
    ensure_mux();
    xSemaphoreTake(s_mux, portMAX_DELAY);
    if (!s_inited && !s_attempted) {
        s_attempted = true;
        s_init_err = audio_init();
        if (s_init_err == ESP_OK) {
            audio_set_volume_level(config_store_get_volume());
            s_inited = true;
            ESP_LOGI(TAG, "audio ready");
        } else {
            ESP_LOGE(TAG, "audio init failed: %s", esp_err_to_name(s_init_err));
        }
    }
    xSemaphoreGive(s_mux);
    return s_inited ? ESP_OK : (s_init_err != ESP_OK ? s_init_err : ESP_FAIL);
}

esp_err_t pod_audio_init(void)
{
    return ensure_init();
}

bool pod_audio_ready(void)
{
    return s_inited;
}

esp_err_t pod_audio_set_volume(uint8_t level)
{
    if (level > AUDIO_VOL_LEVEL_MAX) {
        level = AUDIO_VOL_LEVEL_MAX;
    }
    esp_err_t err = ensure_init();
    if (err != ESP_OK) {
        return err;
    }
    err = audio_set_volume_level(level);
    if (err == ESP_OK) {
        config_store_set_volume_deferred(level);
    }
    return err;
}

uint8_t pod_audio_volume(void)
{
    if (s_inited) {
        return audio_get_volume_level();
    }
    return config_store_get_volume();
}

esp_err_t pod_audio_beep(uint16_t hz, uint16_t ms)
{
    esp_err_t err = ensure_init();
    if (err != ESP_OK) {
        return err;
    }
    return audio_beep(hz, ms, true);
}

esp_err_t pod_audio_play(const char *path)
{
    if (path == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ensure_init();
    if (err != ESP_OK) {
        return err;
    }
    return mp3_player_play(path);
}

void pod_audio_pause(void)
{
    if (s_inited) mp3_player_pause();
}

void pod_audio_resume(void)
{
    if (s_inited) mp3_player_resume();
}

void pod_audio_stop(void)
{
    if (s_inited) mp3_player_stop();
}

void pod_audio_next(void)
{
    if (player_controller_is_ready()) player_controller_next();
}

void pod_audio_prev(void)
{
    if (player_controller_is_ready()) player_controller_prev();
}

void pod_audio_status(pod_audio_status_t *out)
{
    if (out == NULL) {
        return;
    }
    out->volume = pod_audio_volume();
    const mp3_player_state_t st = s_inited ? mp3_player_get_state()
                                           : MP3_STATE_IDLE;
    out->playing = (st == MP3_STATE_PLAYING);
    out->paused = (st == MP3_STATE_PAUSED);
    out->position_s = s_inited ? mp3_player_get_position_s() : 0;
    out->duration_s = s_inited ? mp3_player_get_duration_s() : 0;
}
