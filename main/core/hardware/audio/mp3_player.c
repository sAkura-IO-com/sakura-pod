#include "core/hardware/audio/mp3_player.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "core/api/pod_audio.h"
#include "core/audio_decoders/audio_decoder.h"
#include "core/utils/task_psram.h"

#define PLAYER_PATH_MAX 512
#define PLAYER_PCM_FRAMES 512
#define PLAYER_TASK_STACK (64 * 1024)
#define PLAYER_TASK_PRIO 9
#define PLAYER_TASK_CORE 0
#define PLAYER_IO_MS 30

static const char *TAG = "mp3_player";
static atomic_int s_state = MP3_STATE_IDLE;
/* Only explicit pause/interruption sets this flag. Boot gating is owned by the service. */
static atomic_bool s_paused, s_stop, s_running, s_resume_requested;
static atomic_uint s_seek_serial, s_seek_target, s_position_s, s_duration_s;
static atomic_uint s_stream, s_resume_epoch;
static char s_path[PLAYER_PATH_MAX];
static pod_audio_session_t s_session;
static uint32_t s_generation, s_start_position, s_start_epoch;
static TaskHandle_t s_task;
static StaticSemaphore_t s_task_lock_storage;
static SemaphoreHandle_t s_task_lock;
static mp3_player_stopped_cb_t s_stopped_cb;

static bool supported_rate(uint32_t rate)
{
    return rate == 8000 || rate == 16000 || rate == 22050 || rate == 24000 ||
           rate == 32000 || rate == 44100 || rate == 48000;
}

static void player_task(void *arg)
{
    (void)arg;
    const uint32_t generation = s_generation;
    mp3_player_stop_reason_t reason = MP3_STOP_NATURAL;
    audio_decoder_t *dec = NULL;
    int16_t *pcm = NULL;
    pod_audio_stream_t stream = AUDIO_STREAM_INVALID;
    uint32_t sr = 0, channels = 0, seek_serial = 0;
    uint32_t position_base = s_start_position;
    uint32_t stream_epoch = s_start_epoch;
    size_t pending = 0, offset = 0;
    bool started = false, eof = false;
    char err[128] = "";

    if (atomic_load(&s_stop)) goto cleanup;
    FILE *probe = fopen(s_path, "rb");
    if (!probe) {
        reason = MP3_STOP_FILE_MISSING;
        goto cleanup;
    }
    fclose(probe);
    dec = audio_decoder_open(s_path, err, sizeof(err));
    if (!dec) {
        ESP_LOGE(TAG, "open decoder failed: %s (%s)", s_path, err);
        reason = MP3_STOP_DATA_CORRUPT;
        goto cleanup;
    }
    sr = audio_decoder_sample_rate(dec);
    channels = audio_decoder_channels(dec);
    if (!supported_rate(sr) || (channels != 1 && channels != 2)) {
        reason = MP3_STOP_FORMAT_UNSUPPORTED;
        goto cleanup;
    }
    atomic_store(&s_duration_s, (uint32_t)(audio_decoder_total_frames(dec) / sr));
    if (atomic_load(&s_duration_s) && position_base > atomic_load(&s_duration_s))
        position_base = atomic_load(&s_duration_s);
    if (position_base && audio_decoder_seek(dec, position_base) != ESP_OK) position_base = 0;
    started = position_base > 0; /* restoring/seeking exactly to EOF is not a bad track */
    atomic_store(&s_position_s, position_base);
    if (atomic_load(&s_stop)) goto cleanup;

    pcm = heap_caps_malloc(sizeof(int16_t) * PLAYER_PCM_FRAMES * channels,
                           MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!pcm) pcm = heap_caps_malloc(sizeof(int16_t) * PLAYER_PCM_FRAMES * channels,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pcm) {
        reason = MP3_STOP_OUTPUT_ERROR;
        goto cleanup;
    }
    const pod_audio_stream_config_t config = {
        .sample_rate = sr, .channels = channels, .usage = AUDIO_USAGE_MEDIA,
        .session = s_session,
        .paused = atomic_load(&s_paused) || stream_epoch != pod_audio_intent_epoch(),
    };
    if (pod_audio_stream_open(&config, &stream) != ESP_OK) {
        reason = MP3_STOP_OUTPUT_ERROR;
        goto cleanup;
    }
    atomic_store(&s_stream, stream);
    /* Close the pause-before-open race without turning a boot wait into an explicit pause. */
    if (atomic_load(&s_paused)) pod_audio_stream_pause(stream);

    while (!atomic_load(&s_stop)) {
        if (atomic_exchange(&s_resume_requested, false)) {
            uint32_t epoch = atomic_load(&s_resume_epoch);
            if (pod_audio_stream_resume_at(stream, epoch) == ESP_OK) {
                stream_epoch = epoch;
                atomic_store(&s_paused, false);
            }
        }
        if (stream_epoch != pod_audio_intent_epoch()) {
            atomic_store(&s_paused, true);
            pod_audio_stream_pause(stream);
        }
        pod_audio_system_status_t system;
        pod_audio_system_status(&system);
        if (system.shutting_down) { reason = MP3_STOP_USER; break; }
        pod_audio_stream_status_t status;
        if (pod_audio_stream_get_status(stream, &status) != ESP_OK) {
            reason = MP3_STOP_OUTPUT_ERROR;
            break;
        }
        /* Submitted is the sink boundary (not "heard at the headphones"). Never count
         * decoded, blocked-write, merely accepted, rendered or canceled frames as played. */
        atomic_store(&s_position_s, position_base + (uint32_t)(status.submitted_frames / sr));
        atomic_store(&s_state, status.paused || status.interrupted || atomic_load(&s_paused)
                                  ? MP3_STATE_PAUSED : MP3_STATE_PLAYING);

        uint32_t requested = atomic_load(&s_seek_serial);
        if (requested != seek_serial) {
            uint32_t target = atomic_load(&s_seek_target);
            uint32_t duration = atomic_load(&s_duration_s);
            if (duration && target > duration) target = duration;
            pod_audio_stream_flush(stream); /* this stream only; never resume a safety gate */
            pending = offset = 0;
            eof = false;
            if (audio_decoder_seek(dec, target) == ESP_OK) {
                position_base = target;
                if (target) started = true;
            } else {
                position_base = atomic_load(&s_position_s);
                ESP_LOGW(TAG, "seek to %u s failed", (unsigned)target);
            }
            atomic_store(&s_position_s, position_base);
            seek_serial = requested;
            continue;
        }
        /* The service permits boot-wait streams to prefill, but explicit pause must
         * retain both its FIFO and the producer's not-yet-accepted PCM suffix. */
        if (atomic_load(&s_paused) || status.interrupted ||
            (status.paused && !system.boot_pending)) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(PLAYER_IO_MS));
            continue;
        }
        if (eof) {
            esp_err_t result = pod_audio_stream_drain(stream, PLAYER_IO_MS);
            if (result == ESP_OK) break; /* includes this stream's SRC/sink tail */
            if (result != ESP_ERR_TIMEOUT && result != ESP_ERR_INVALID_STATE) {
                reason = MP3_STOP_OUTPUT_ERROR;
                break;
            }
            /* Pause/seek/stop and boot resolution remain observable during drain. */
            vTaskDelay(1);
            continue;
        }
        if (offset == pending) {
            int frames = audio_decoder_read(dec, pcm, PLAYER_PCM_FRAMES);
            if (frames < 0) {
                reason = MP3_STOP_DATA_CORRUPT;
                break;
            }
            if (!frames) {
                eof = true;
                continue;
            }
            started = true;
            pending = (size_t)frames;
            offset = 0;
        }
        if (atomic_load(&s_stop) || atomic_load(&s_paused) ||
            atomic_load(&s_seek_serial) != seek_serial) continue;
        size_t written = 0;
        esp_err_t result = pod_audio_stream_write(stream, pcm + offset * channels,
                                                  pending - offset, PLAYER_IO_MS, &written);
        offset += written; /* partial acceptance is valid even when result != ESP_OK */
        if (result != ESP_OK && result != ESP_ERR_TIMEOUT && result != ESP_ERR_INVALID_STATE) {
            reason = MP3_STOP_OUTPUT_ERROR;
            break;
        }
        if (!written) vTaskDelay(1);
    }

cleanup:
    if (atomic_load(&s_stop)) reason = MP3_STOP_USER;
    else if (!started && reason == MP3_STOP_NATURAL) reason = MP3_STOP_DATA_CORRUPT;
    if (stream) {
        pod_audio_stream_status_t status;
        if (sr && pod_audio_stream_get_status(stream, &status) == ESP_OK)
            atomic_store(&s_position_s, position_base + (uint32_t)(status.submitted_frames / sr));
        if (reason != MP3_STOP_NATURAL) {
            /* Stop submitting before potentially expensive decoder teardown. The
             * stream stays registered until its SD reader has actually closed. */
            pod_audio_stream_pause(stream);
            pod_audio_stream_flush(stream);
        }
    }
    free(pcm);
    /* A closed stream is the shutdown acknowledgement: release SD reads FIRST. */
    if (dec) audio_decoder_close(dec);
    atomic_store(&s_stream, AUDIO_STREAM_INVALID);
    if (stream) pod_audio_stream_close(stream);
    atomic_store(&s_state, MP3_STATE_IDLE);
    mp3_player_stopped_cb_t cb = s_stopped_cb;
    if (cb) cb(reason, generation);
    ESP_LOGI(TAG, "player task exit (reason=%d, generation=%u)", reason, (unsigned)generation);
    if (s_task_lock != NULL) xSemaphoreTake(s_task_lock, portMAX_DELAY);
    s_task = NULL;
    atomic_store(&s_running, false); /* final shared access before deleting this task */
    if (s_task_lock != NULL) xSemaphoreGive(s_task_lock);
    vTaskDelete(NULL);
}

esp_err_t mp3_player_start(const char *path, audio_session_t session, bool paused,
                           uint32_t position_s, uint32_t generation, uint32_t intent_epoch)
{
    if (!path || !path[0] || strlen(path) >= sizeof(s_path)) return ESP_ERR_INVALID_ARG;
    mp3_player_stop();
    if (mp3_player_wait_stopped(3000) != ESP_OK) return ESP_ERR_TIMEOUT;
    pod_audio_system_status_t system;
    pod_audio_system_status(&system);
    if (system.shutting_down) return ESP_ERR_INVALID_STATE;

    snprintf(s_path, sizeof(s_path), "%s", path);
    s_session = session;
    s_generation = generation;
    s_start_position = position_s;
    s_start_epoch = intent_epoch;
    atomic_store(&s_stop, false);
    atomic_store(&s_resume_requested, false);
    atomic_store(&s_paused, paused);
    atomic_store(&s_seek_serial, 0);
    atomic_store(&s_seek_target, 0);
    atomic_store(&s_position_s, position_s);
    atomic_store(&s_duration_s, 0);
    atomic_store(&s_state, paused ? MP3_STATE_PAUSED : MP3_STATE_PLAYING);
    atomic_store(&s_running, true);
    if (s_task_lock == NULL) {
        s_task_lock = xSemaphoreCreateMutexStatic(&s_task_lock_storage);
    }
    TaskHandle_t task = NULL;
    if (task_create_psram_stack(player_task, "mp3_play", PLAYER_TASK_STACK, NULL,
                                PLAYER_TASK_PRIO, &task, PLAYER_TASK_CORE) != pdPASS) {
        atomic_store(&s_running, false);
        atomic_store(&s_state, MP3_STATE_IDLE);
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(s_task_lock, portMAX_DELAY);
    if (atomic_load(&s_running)) s_task = task;
    xSemaphoreGive(s_task_lock);
    return ESP_OK;
}

esp_err_t mp3_player_play(const char *path)
{
    return mp3_player_start(path, 0, false, 0, 0, pod_audio_intent_epoch());
}

/* Safe from the service control callback: only atomic flags, no locks/Flash/waits. */
void mp3_player_interrupt(void)
{
    atomic_store(&s_resume_requested, false);
    atomic_store(&s_paused, true);
    if (atomic_load(&s_running)) atomic_store(&s_state, MP3_STATE_PAUSED);
}

esp_err_t mp3_player_pause(void)
{
    if (!atomic_load(&s_running)) return ESP_ERR_INVALID_STATE;
    mp3_player_interrupt();
    pod_audio_stream_t stream = atomic_load(&s_stream);
    return stream ? pod_audio_stream_pause(stream) : ESP_OK;
}

esp_err_t mp3_player_resume_at(uint32_t intent_epoch)
{
    if (!atomic_load(&s_running) || atomic_load(&s_stop) ||
        intent_epoch != pod_audio_intent_epoch()) return ESP_ERR_INVALID_STATE;
    /* Producer applies this after open, with the original epoch validated again
     * under the service lock. No delayed resume can clear a newer interruption. */
    atomic_store(&s_resume_epoch, intent_epoch);
    atomic_store(&s_resume_requested, true);
    if (s_task_lock != NULL && xSemaphoreTake(s_task_lock, 0) == pdTRUE) {
        if (atomic_load(&s_running) && s_task != NULL) xTaskNotifyGive(s_task);
        xSemaphoreGive(s_task_lock);
    }
    return ESP_OK;
}

esp_err_t mp3_player_resume(void)
{
    return mp3_player_resume_at(pod_audio_intent_epoch());
}

esp_err_t mp3_player_stop(void)
{
    /* Bounded write/drain calls observe this without blocking the service callback. */
    atomic_store(&s_stop, true);
    return ESP_OK;
}

esp_err_t mp3_player_wait_stopped(uint32_t timeout_ms)
{
    for (uint32_t waited = 0; atomic_load(&s_running) && waited < timeout_ms;) {
        uint32_t step = timeout_ms - waited < 10 ? timeout_ms - waited : 10;
        vTaskDelay(pdMS_TO_TICKS(step) ? pdMS_TO_TICKS(step) : 1);
        waited += step;
    }
    return atomic_load(&s_running) ? ESP_ERR_TIMEOUT : ESP_OK;
}

esp_err_t mp3_player_seek(uint32_t target_s)
{
    if (!atomic_load(&s_running)) return ESP_ERR_INVALID_STATE;
    atomic_store(&s_seek_target, target_s);
    atomic_fetch_add(&s_seek_serial, 1);
    return ESP_OK;
}

mp3_player_state_t mp3_player_get_state(void) { return atomic_load(&s_state); }
uint32_t mp3_player_get_position_s(void) { return atomic_load(&s_position_s); }
uint32_t mp3_player_get_duration_s(void) { return atomic_load(&s_duration_s); }
void mp3_player_set_stopped_callback(mp3_player_stopped_cb_t cb) { s_stopped_cb = cb; }
esp_err_t mp3_player_beep(uint16_t freq_hz, uint16_t ms, bool decay)
{
    return pod_audio_beep_ex(freq_hz, ms, decay);
}
