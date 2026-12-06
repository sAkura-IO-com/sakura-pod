#include "core/hardware/audio/mp3_player.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "core/api/pod_audio.h"
#include "core/audio_decoders/audio_codec_registry.h"
#include "core/hardware/audio/audio.h"
#include "core/hardware/audio/eq.h"
#include "core/music/tag_reader.h"
#include "core/storage/config_store.h"
#include "core/utils/task_psram.h"

#define PLAYER_PATH_MAX 512
#define PLAYER_PCM_FRAMES 512
#define PLAYER_TASK_STACK (64 * 1024)
#define PLAYER_TASK_PRIO 9
/* Core 1：WiFi 驱动任务（prio 23）固定在 Core 0，连接/扫描时会把解码和
   I2S 喂数据任务饿到超过 48ms 的 DMA 余量，Wireless 一开就卡顿。 */
#define PLAYER_TASK_CORE 1
#define PLAYER_IO_MS 30
#define SILENCE_THRESH      0.002f
#define SILENCE_LEAD_MAX_S  15u
#define SILENCE_TRAIL_MAX_S 6u

static const char *TAG = "mp3_player";
static atomic_int s_state = MP3_STATE_IDLE;
/* Only explicit pause/interruption sets this flag. Boot gating is owned by the service. */
static atomic_bool s_paused, s_stop, s_running, s_resume_requested;
static atomic_uint s_seek_serial, s_seek_target, s_position_s, s_duration_s;
static atomic_uint s_stream, s_resume_epoch, s_pause_seq, s_resume_seq;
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
           rate == 32000 || rate == 44100 || rate == 48000 ||
           rate == 88200 || rate == 96000;
}

static int first_active_frame(const float *buf, int frames, uint32_t ch)
{
    for (int f = 0; f < frames; f++) {
        for (uint32_t c = 0; c < ch; c++) {
            if (fabsf(buf[(size_t)f * ch + c]) > SILENCE_THRESH) {
                return f;
            }
        }
    }
    return frames;
}

static bool chunk_is_silent(const float *buf, int frames, uint32_t ch)
{
    return first_active_frame(buf, frames, ch) == frames;
}

static void hold_push(float *hold, size_t cap, size_t *head, size_t *count,
                      const float *src, size_t frames, uint32_t ch)
{
    size_t tail = (*head + *count) % cap;
    size_t first = cap - tail;
    if (first > frames) first = frames;
    memcpy(hold + tail * ch, src, first * ch * sizeof(float));
    if (frames > first) {
        memcpy(hold, src + first * ch, (frames - first) * ch * sizeof(float));
    }
    *count += frames;
}

static size_t hold_pop(float *hold, size_t cap, size_t *head, size_t *count,
                       float *dst, size_t max_frames, uint32_t ch)
{
    size_t n = (*count < max_frames) ? *count : max_frames;
    if (n == 0) return 0;
    size_t first = cap - *head;
    if (first > n) first = n;
    memcpy(dst, hold + (*head) * ch, first * ch * sizeof(float));
    if (n > first) {
        memcpy(dst + first * ch, hold, (n - first) * ch * sizeof(float));
    }
    *head = (*head + n) % cap;
    *count -= n;
    return n;
}

static const char *state_name(mp3_player_state_t state)
{
    return state == MP3_STATE_PLAYING ? "PLAYING" :
           state == MP3_STATE_PAUSED ? "PAUSED" : "IDLE";
}

static void log_task_context(const char *what)
{
    ESP_LOGI(TAG, "%s: task=%s sp=%p stack_hwm=%u int_free=%u psram_free=%u",
             what, pcTaskGetName(NULL), esp_cpu_get_sp(),
             (unsigned)uxTaskGetStackHighWaterMark(NULL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static void player_task(void *arg)
{
    (void)arg;
    const uint32_t generation = s_generation;
    mp3_player_stop_reason_t reason = MP3_STOP_NATURAL;
    audio_codec_t *dec = NULL;
    float *pcm = NULL;
    float *pcm_stage = NULL;
    float *hold_buf = NULL;
    size_t hold_cap = 0, hold_head = 0, hold_count = 0;
    size_t staged_frames = 0, lead_skipped = 0;
    bool staged_active = false, flushing_hold = false;
    bool skip_silence = config_store_get_skip_silence();
    bool leading_skip = false;
    pod_audio_stream_t stream = AUDIO_STREAM_INVALID;
    uint32_t sr = 0, channels = 0, seek_serial = 0;
    uint32_t position_base = s_start_position;
    uint32_t stream_epoch = s_start_epoch;
    size_t pending = 0, offset = 0;
    bool started = false, eof = false, epoch_gate_logged = false;
    mp3_player_state_t last_state = MP3_STATE_IDLE;
    char err[128] = "";

    ESP_LOGI(TAG, "task enter: gen=%u session=%u paused=%d pos=%u epoch=%u path=%s",
             (unsigned)generation, (unsigned)s_session, (int)atomic_load(&s_paused),
             (unsigned)position_base, (unsigned)stream_epoch, s_path);
    log_task_context("task enter ctx");

    if (atomic_load(&s_stop)) goto cleanup;
    FILE *probe = fopen(s_path, "rb");
    if (!probe) {
        ESP_LOGW(TAG, "probe open failed: %s", s_path);
        reason = MP3_STOP_FILE_MISSING;
        goto cleanup;
    }
    fclose(probe);
    dec = audio_codec_open(s_path, err, sizeof(err));
    if (!dec) {
        ESP_LOGE(TAG, "open decoder failed: %s (%s)", s_path, err);
        reason = MP3_STOP_DATA_CORRUPT;
        goto cleanup;
    }
    eq_reset_state();
    uint32_t rg_q16 = config_store_get_replay_gain()
                          ? tag_reader_read_replay_gain(s_path)
                          : AUDIO_REPLAY_GAIN_UNITY;
    audio_set_replay_gain(rg_q16);
    sr = audio_codec_sample_rate(dec);
    channels = audio_codec_channels(dec);
    if (!supported_rate(sr) || (channels != 1 && channels != 2)) {
        ESP_LOGW(TAG, "unsupported format: %uHz %uch",
                 (unsigned)sr, (unsigned)channels);
        reason = MP3_STOP_FORMAT_UNSUPPORTED;
        goto cleanup;
    }
    atomic_store(&s_duration_s, (uint32_t)(audio_codec_total_frames(dec) / sr));
    if (atomic_load(&s_duration_s) && position_base > atomic_load(&s_duration_s))
        position_base = atomic_load(&s_duration_s);
    ESP_LOGI(TAG, "decoder ready: %uHz %uch total=%llu frames duration=%us",
             (unsigned)sr, (unsigned)channels,
             (unsigned long long)audio_codec_total_frames(dec),
             (unsigned)atomic_load(&s_duration_s));
    if (position_base) {
        esp_err_t seek_err = audio_codec_seek(dec, position_base);
        ESP_LOGI(TAG, "restore seek: target=%us result=%s pos=%us",
                 (unsigned)position_base, esp_err_to_name(seek_err),
                 (unsigned)(seek_err == ESP_OK ? position_base : 0));
        if (seek_err != ESP_OK) position_base = 0;
    }
    started = position_base > 0; /* restoring/seeking exactly to EOF is not a bad track */
    leading_skip = skip_silence && (position_base == 0);
    atomic_store(&s_position_s, position_base);
    if (atomic_load(&s_stop)) goto cleanup;

    const size_t pcm_bytes = sizeof(float) * PLAYER_PCM_FRAMES * channels;
    const char *pcm_caps = "psram";
    pcm = heap_caps_malloc(pcm_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pcm) {
        pcm_caps = "internal";
        pcm = heap_caps_malloc(pcm_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (!pcm) {
        ESP_LOGE(TAG, "pcm alloc failed: bytes=%u int_free=%u psram_free=%u",
                 (unsigned)pcm_bytes,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        reason = MP3_STOP_OUTPUT_ERROR;
        goto cleanup;
    }
    ESP_LOGI(TAG, "pcm buffer: %u bytes at %p (%s) int_free=%u psram_free=%u",
             (unsigned)pcm_bytes, pcm, pcm_caps,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    if (skip_silence) {
        hold_cap = (size_t)sr * SILENCE_TRAIL_MAX_S;
        if (hold_cap < PLAYER_PCM_FRAMES * 2u) hold_cap = PLAYER_PCM_FRAMES * 2u;
        hold_buf = heap_caps_malloc(hold_cap * channels * sizeof(float),
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        pcm_stage = heap_caps_malloc(pcm_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!hold_buf || !pcm_stage) {
            heap_caps_free(hold_buf);
            heap_caps_free(pcm_stage);
            hold_buf = NULL;
            pcm_stage = NULL;
            hold_cap = 0;
        }
    }
    const pod_audio_stream_config_t config = {
        .sample_rate = sr, .channels = channels, .usage = AUDIO_USAGE_MEDIA,
        .session = s_session,
        .paused = atomic_load(&s_paused) || stream_epoch != pod_audio_intent_epoch(),
    };
    esp_err_t open_err = pod_audio_stream_open(&config, &stream);
    ESP_LOGI(TAG, "stream open: id=0x%08x api=%s sr=%u ch=%u paused=%d session=%u "
                  "open_epoch=%u intent_epoch=%u int_free=%u psram_free=%u",
             (unsigned)stream, esp_err_to_name(open_err), (unsigned)sr,
             (unsigned)channels, (int)config.paused, (unsigned)s_session,
             (unsigned)stream_epoch, (unsigned)pod_audio_intent_epoch(),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    if (open_err != ESP_OK) {
        reason = MP3_STOP_OUTPUT_ERROR;
        goto cleanup;
    }
    atomic_store(&s_stream, stream);
    /* Close the pause-before-open race without turning a boot wait into an explicit pause. */
    if (atomic_load(&s_paused)) {
        esp_err_t pause_err = pod_audio_stream_pause(stream);
        ESP_LOGI(TAG, "initial pause: id=0x%08x api=%s", (unsigned)stream,
                 esp_err_to_name(pause_err));
    }

    while (!atomic_load(&s_stop)) {
        if (atomic_exchange(&s_resume_requested, false)) {
            uint32_t epoch = atomic_load(&s_resume_epoch);
            uint32_t seq = atomic_load(&s_resume_seq);
            if (atomic_load(&s_pause_seq) == seq && !atomic_load(&s_stop)) {
                esp_err_t resume_err = pod_audio_stream_resume_at(stream, epoch);
                ESP_LOGI(TAG, "resume request: id=0x%08x epoch=%u api=%s", (unsigned)stream,
                         (unsigned)epoch, esp_err_to_name(resume_err));
                if (resume_err == ESP_OK) {
                    if (atomic_load(&s_pause_seq) != seq) {
                        pod_audio_stream_pause(stream);
                        atomic_store(&s_paused, true);
                    } else {
                        stream_epoch = epoch;
                        atomic_store(&s_paused, false);
                        epoch_gate_logged = false;
                    }
                }
            }
        }
        uint32_t intent_epoch = pod_audio_intent_epoch();
        if (stream_epoch != intent_epoch) {
            atomic_store(&s_paused, true);
            if (!epoch_gate_logged) {
                ESP_LOGW(TAG, "intent gate: stream_epoch=%u intent_epoch=%u, pausing",
                         (unsigned)stream_epoch, (unsigned)intent_epoch);
                epoch_gate_logged = true;
            }
            pod_audio_stream_pause(stream);
        }
        pod_audio_system_status_t system;
        pod_audio_system_status(&system);
        if (system.shutting_down) {
            ESP_LOGW(TAG, "system shutting down, stop playback");
            reason = MP3_STOP_USER;
            break;
        }
        pod_audio_stream_status_t status;
        esp_err_t status_err = pod_audio_stream_get_status(stream, &status);
        if (status_err != ESP_OK) {
            ESP_LOGW(TAG, "stream status failed: id=0x%08x api=%s", (unsigned)stream,
                     esp_err_to_name(status_err));
            reason = MP3_STOP_OUTPUT_ERROR;
            break;
        }
        /* Submitted is the sink boundary (not "heard at the headphones"). Never count
         * decoded, blocked-write, merely accepted, rendered or canceled frames as played. */
        atomic_store(&s_position_s, position_base + (uint32_t)(status.submitted_frames / sr));
        mp3_player_state_t state = status.paused || status.interrupted || atomic_load(&s_paused)
                                  ? MP3_STATE_PAUSED : MP3_STATE_PLAYING;
        atomic_store(&s_state, state);
        if (state != last_state) {
            ESP_LOGI(TAG, "state %s -> %s: submitted=%llu accepted=%llu rendered=%llu "
                          "buffered=%u paused=%d interrupted=%d draining=%d pos=%us",
                     state_name(last_state), state_name(state),
                     (unsigned long long)status.submitted_frames,
                     (unsigned long long)status.accepted_frames,
                     (unsigned long long)status.rendered_frames,
                     (unsigned)status.buffered_frames, (int)status.paused,
                     (int)status.interrupted, (int)status.draining,
                     (unsigned)atomic_load(&s_position_s));
            last_state = state;
        }

        uint32_t requested = atomic_load(&s_seek_serial);
        if (requested != seek_serial) {
            uint32_t target = atomic_load(&s_seek_target);
            uint32_t duration = atomic_load(&s_duration_s);
            if (duration && target > duration) target = duration;
            esp_err_t flush_err = pod_audio_stream_flush(stream); /* this stream only; never resume a safety gate */
            pending = offset = 0;
            hold_head = hold_count = 0;
            flushing_hold = false;
            staged_active = false;
            leading_skip = false;
            eof = false;
            esp_err_t seek_err = audio_codec_seek(dec, target);
            if (seek_err == ESP_OK) {
                position_base = target;
                if (target) started = true;
            } else {
                position_base = atomic_load(&s_position_s);
            }
            ESP_LOGI(TAG, "seek: target=%us flush=%s seek=%s pos=%us serial=%u",
                     (unsigned)target, esp_err_to_name(flush_err),
                     esp_err_to_name(seek_err), (unsigned)position_base,
                     (unsigned)requested);
            atomic_store(&s_position_s, position_base);
            seek_serial = requested;
            continue;
        }
        /* Explicit pause must retain both its FIFO and the producer's
         * not-yet-accepted PCM suffix. */
        if (atomic_load(&s_paused) || status.interrupted || status.paused) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(PLAYER_IO_MS));
            continue;
        }
        if (eof) {
            esp_err_t result = pod_audio_stream_drain(stream, PLAYER_IO_MS);
            if (result == ESP_OK) {
                ESP_LOGI(TAG, "drain complete: id=0x%08x submitted=%llu pos=%us",
                         (unsigned)stream,
                         (unsigned long long)status.submitted_frames,
                         (unsigned)atomic_load(&s_position_s));
                break; /* includes this stream's SRC/sink tail */
            }
            if (result != ESP_ERR_TIMEOUT && result != ESP_ERR_INVALID_STATE) {
                ESP_LOGW(TAG, "drain failed: id=0x%08x api=%s", (unsigned)stream,
                         esp_err_to_name(result));
                reason = MP3_STOP_OUTPUT_ERROR;
                break;
            }
            /* Pause/seek/stop remain observable during drain. */
            vTaskDelay(1);
            continue;
        }
        if (offset == pending) {
            if (hold_count > 0 &&
                (flushing_hold || hold_count > hold_cap - PLAYER_PCM_FRAMES)) {
                pending = hold_pop(hold_buf, hold_cap, &hold_head, &hold_count,
                                   pcm, PLAYER_PCM_FRAMES, channels);
                offset = 0;
                if (hold_count == 0) flushing_hold = false;
                continue;
            }
            if (staged_active) {
                memcpy(pcm, pcm_stage, staged_frames * channels * sizeof(float));
                pending = staged_frames;
                offset = 0;
                staged_active = false;
                continue;
            }
            int frames = audio_codec_read(dec, pcm, PLAYER_PCM_FRAMES);
            if (frames < 0) {
                ESP_LOGW(TAG, "decoder read failed: pos=%us",
                         (unsigned)atomic_load(&s_position_s));
                reason = MP3_STOP_DATA_CORRUPT;
                break;
            }
            if (!frames) {
                if (hold_count > 0) {
                    ESP_LOGI(TAG, "gapless: trimmed %u trailing silent frames (%u ms)",
                             (unsigned)hold_count,
                             (unsigned)(hold_count * 1000u / sr));
                    hold_count = 0;
                }
                eof = true;
                ESP_LOGI(TAG, "decoder EOF: pos=%us submitted=%llu",
                         (unsigned)atomic_load(&s_position_s),
                         (unsigned long long)status.submitted_frames);
                continue;
            }
            if (leading_skip) {
                int first = first_active_frame(pcm, frames, channels);
                if (first < frames) {
                    leading_skip = false;
                    lead_skipped += (size_t)first;
                    if (lead_skipped > 0) {
                        ESP_LOGI(TAG, "gapless: skipped %u leading silent frames (%u ms)",
                                 (unsigned)lead_skipped,
                                 (unsigned)(lead_skipped * 1000u / sr));
                    }
                    started = true;
                    pending = (size_t)frames;
                    offset = (size_t)first;
                } else if (lead_skipped + (size_t)frames >= (size_t)sr * SILENCE_LEAD_MAX_S) {
                    leading_skip = false;
                    started = true;
                    pending = (size_t)frames;
                    offset = 0;
                } else {
                    lead_skipped += (size_t)frames;
                    continue;
                }
            } else if (hold_buf != NULL && chunk_is_silent(pcm, frames, channels)) {
                hold_push(hold_buf, hold_cap, &hold_head, &hold_count,
                          pcm, (size_t)frames, channels);
                continue;
            } else if (hold_count > 0) {
                memcpy(pcm_stage, pcm, (size_t)frames * channels * sizeof(float));
                staged_frames = (size_t)frames;
                staged_active = true;
                flushing_hold = true;
                started = true;
                continue;
            } else {
                started = true;
                pending = (size_t)frames;
                offset = 0;
            }
        }
        if (atomic_load(&s_stop) || atomic_load(&s_paused) ||
            atomic_load(&s_seek_serial) != seek_serial) continue;
        size_t written = 0;
        esp_err_t result = pod_audio_stream_write(stream, pcm + offset * channels,
                                                  pending - offset, PLAYER_IO_MS, &written);
        offset += written; /* partial acceptance is valid even when result != ESP_OK */
        if (result != ESP_OK && result != ESP_ERR_TIMEOUT && result != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "stream write failed: id=0x%08x api=%s written=%u/%u",
                     (unsigned)stream, esp_err_to_name(result), (unsigned)written,
                     (unsigned)(pending - (offset - written)));
            reason = MP3_STOP_OUTPUT_ERROR;
            break;
        }
        if (!written) vTaskDelay(1);
    }

cleanup:
    if (atomic_load(&s_stop)) reason = MP3_STOP_USER;
    else if (!started && reason == MP3_STOP_NATURAL) reason = MP3_STOP_DATA_CORRUPT;
    ESP_LOGI(TAG, "cleanup begin: reason=%d gen=%u stream=0x%08x started=%d eof=%d "
                  "pos_base=%u pos=%u pending=%u offset=%u",
             (int)reason, (unsigned)generation, (unsigned)stream, (int)started, (int)eof,
             (unsigned)position_base, (unsigned)atomic_load(&s_position_s),
             (unsigned)pending, (unsigned)offset);
    log_task_context("cleanup ctx");
    if (stream) {
        pod_audio_stream_status_t status;
        if (sr && pod_audio_stream_get_status(stream, &status) == ESP_OK)
            atomic_store(&s_position_s, position_base + (uint32_t)(status.submitted_frames / sr));
        if (reason != MP3_STOP_NATURAL) {
            /* Stop submitting before potentially expensive decoder teardown. The
             * stream stays registered until its SD reader has actually closed. */
            esp_err_t pause_err = pod_audio_stream_pause(stream);
            esp_err_t flush_err = pod_audio_stream_flush(stream);
            ESP_LOGI(TAG, "cleanup gate: stream=0x%08x pause=%s flush=%s",
                     (unsigned)stream, esp_err_to_name(pause_err),
                     esp_err_to_name(flush_err));
        }
    }
    free(pcm);
    heap_caps_free(pcm_stage);
    heap_caps_free(hold_buf);
    /* A closed stream is the shutdown acknowledgement: release SD reads FIRST. */
    if (dec) {
        ESP_LOGI(TAG, "decoder close begin");
        audio_codec_close(dec);
        ESP_LOGI(TAG, "decoder close done");
    }
    atomic_store(&s_stream, AUDIO_STREAM_INVALID);
    if (stream) {
        esp_err_t close_err = pod_audio_stream_close(stream);
        ESP_LOGI(TAG, "stream close done: id=0x%08x api=%s", (unsigned)stream,
                 esp_err_to_name(close_err));
    }
    atomic_store(&s_state, MP3_STATE_IDLE);
    mp3_player_stopped_cb_t cb = s_stopped_cb;
    if (cb) cb(reason, generation);
    ESP_LOGI(TAG, "player task exit (reason=%d, generation=%u, stack_hwm=%u sp=%p)",
             reason, (unsigned)generation,
             (unsigned)uxTaskGetStackHighWaterMark(NULL), esp_cpu_get_sp());
    if (s_task_lock != NULL) xSemaphoreTake(s_task_lock, portMAX_DELAY);
    s_task = NULL;
    atomic_store(&s_running, false); /* final shared access before deleting this task */
    if (s_task_lock != NULL) xSemaphoreGive(s_task_lock);
    task_psram_exit();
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
    ESP_LOGI(TAG, "start: path=%s session=%u paused=%d pos=%u gen=%u epoch=%u",
             s_path, (unsigned)s_session, (int)paused, (unsigned)position_s,
             (unsigned)generation, (unsigned)intent_epoch);
    if (task_create_psram_stack(player_task, "mp3_play", PLAYER_TASK_STACK, NULL,
                                PLAYER_TASK_PRIO, &task, PLAYER_TASK_CORE) != pdPASS) {
        ESP_LOGE(TAG, "create player task failed (stack=%u int free=%u psram free=%u)",
                 (unsigned)PLAYER_TASK_STACK,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        atomic_store(&s_running, false);
        atomic_store(&s_state, MP3_STATE_IDLE);
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(s_task_lock, portMAX_DELAY);
    if (atomic_load(&s_running)) s_task = task;
    xSemaphoreGive(s_task_lock);
    ESP_LOGI(TAG, "start accepted: gen=%u task=%p", (unsigned)generation, (void *)task);
    return ESP_OK;
}

esp_err_t mp3_player_play(const char *path)
{
    return mp3_player_start(path, 0, false, 0, 0, pod_audio_intent_epoch());
}

/* Safe from the service control callback: only atomic flags, no locks/Flash/waits. */
void mp3_player_interrupt(void)
{
    atomic_fetch_add(&s_pause_seq, 1);
    atomic_store(&s_resume_requested, false);
    atomic_store(&s_paused, true);
    if (atomic_load(&s_running)) atomic_store(&s_state, MP3_STATE_PAUSED);
}

esp_err_t mp3_player_pause(void)
{
    if (!atomic_load(&s_running)) return ESP_ERR_INVALID_STATE;
    mp3_player_interrupt();
    pod_audio_stream_t stream = atomic_load(&s_stream);
    esp_err_t err = stream ? pod_audio_stream_pause(stream) : ESP_OK;
    ESP_LOGI(TAG, "pause request: stream=0x%08x api=%s", (unsigned)stream,
             esp_err_to_name(err));
    return err;
}

esp_err_t mp3_player_resume_at(uint32_t intent_epoch)
{
    if (!atomic_load(&s_running) || atomic_load(&s_stop) ||
        intent_epoch != pod_audio_intent_epoch()) {
        ESP_LOGW(TAG, "resume rejected: running=%d stop=%d epoch=%u intent=%u",
                 (int)atomic_load(&s_running), (int)atomic_load(&s_stop),
                 (unsigned)intent_epoch, (unsigned)pod_audio_intent_epoch());
        return ESP_ERR_INVALID_STATE;
    }
    /* Producer applies this after open, with the original epoch validated again
     * under the service lock. No delayed resume can clear a newer interruption. */
    uint32_t seq = atomic_load(&s_pause_seq);
    atomic_store(&s_resume_epoch, intent_epoch);
    atomic_store(&s_resume_seq, seq);
    atomic_store(&s_resume_requested, true);
    if (s_task_lock != NULL && xSemaphoreTake(s_task_lock, 0) == pdTRUE) {
        if (atomic_load(&s_running) && s_task != NULL) xTaskNotifyGive(s_task);
        xSemaphoreGive(s_task_lock);
    }
    ESP_LOGI(TAG, "resume request queued: epoch=%u", (unsigned)intent_epoch);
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
    if (!atomic_load(&s_running)) {
        ESP_LOGW(TAG, "seek rejected: not running (target=%us)", (unsigned)target_s);
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&s_seek_target, target_s);
    uint32_t serial = atomic_fetch_add(&s_seek_serial, 1) + 1;
    ESP_LOGI(TAG, "seek request queued: target=%us serial=%u", (unsigned)target_s,
             (unsigned)serial);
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
