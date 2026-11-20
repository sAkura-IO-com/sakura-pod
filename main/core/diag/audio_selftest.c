#include "sdkconfig.h"
#if CONFIG_POD_AUDIO_SELFTEST

#include "core/diag/audio_selftest.h"
#include "core/api/pod.h"
#include "core/utils/task_psram.h"

#include <math.h>
#include <stdatomic.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_private/esp_clk.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TEST_LANES 4
#define TEST_FRAMES 256

static const char *TAG = "audio_selftest";
static const uint32_t s_rates[TEST_LANES] = {8000, 16000, 44100, 48000};
static const uint8_t s_channels[TEST_LANES] = {1, 1, 2, 2};
static int16_t s_wave[256];
static atomic_bool s_stop[TEST_LANES];
static atomic_uint s_finished;
static atomic_uint s_failed;
static atomic_bool s_started;
static uint64_t s_submitted[TEST_LANES];

static void tone_task(void *arg)
{
    unsigned lane = (unsigned)(uintptr_t)arg;
    uint32_t rate = s_rates[lane];
    uint8_t channels = s_channels[lane];
    const pod_audio_stream_config_t config = {
        .sample_rate = rate,
        .channels = channels,
        .usage = AUDIO_USAGE_MEDIA,
        .paused = true,
    };
    pod_audio_stream_t stream = AUDIO_STREAM_INVALID;
    int16_t *pcm = heap_caps_malloc(TEST_FRAMES * channels * sizeof(*pcm),
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    esp_err_t err = pcm ? pod_audio_stream_open(&config, &stream) : ESP_ERR_NO_MEM;
    if (err != ESP_OK) goto done;
    err = pod_audio_stream_resume(stream);
    if (err != ESP_OK) goto done;
    uint32_t phase = 0;
    uint32_t step = (uint32_t)(((uint64_t)(220 + lane * 110) << 32) / rate);
    while (!atomic_load(&s_stop[lane])) {
        pod_audio_stream_status_t state;
        pod_audio_system_status_t system;
        pod_audio_system_status(&system);
        if (system.shutting_down) break;
        err = pod_audio_stream_get_status(stream, &state);
        if (err != ESP_OK) break;
        if (state.interrupted || state.paused) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        for (unsigned frame = 0; frame < TEST_FRAMES; ++frame) {
            int16_t sample = s_wave[phase >> 24];
            phase += step;
            for (unsigned ch = 0; ch < channels; ++ch) pcm[frame * channels + ch] = sample;
        }
        size_t offset = 0;
        while (offset < TEST_FRAMES && !atomic_load(&s_stop[lane])) {
            size_t written = 0;
            err = pod_audio_stream_write(stream, pcm + offset * channels,
                                         TEST_FRAMES - offset, 50, &written);
            offset += written;
            if (err == ESP_ERR_INVALID_STATE) break;
            if (err != ESP_OK && err != ESP_ERR_TIMEOUT) goto done;
        }
    }
    err = pod_audio_stream_drain(stream, 2000);
    pod_audio_stream_status_t state;
    if (pod_audio_stream_get_status(stream, &state) == ESP_OK) {
        s_submitted[lane] = state.submitted_frames;
        ESP_LOGI(TAG, "lane %u: accepted=%llu rendered=%llu submitted=%llu canceled=%llu",
                 lane, (unsigned long long)state.accepted_frames,
                 (unsigned long long)state.rendered_frames,
                 (unsigned long long)state.submitted_frames,
                 (unsigned long long)state.canceled_frames);
        if (state.interrupted) err = ESP_OK;
    }
done:
    if (stream) {
        esp_err_t close_err = pod_audio_stream_close(stream);
        if (err == ESP_OK) err = close_err;
    }
    heap_caps_free(pcm);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "lane %u failed: %s", lane, esp_err_to_name(err));
        atomic_fetch_or(&s_failed, 1u << lane);
    }
    atomic_fetch_or(&s_finished, 1u << lane);
    vTaskDelete(NULL);
}

static void test_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(3000));
    pod_audio_stop();
    int64_t deadline = esp_timer_get_time() + 5000000;
    pod_audio_system_status_t status;
    do {
        pod_audio_system_status(&status);
        if (!status.streams) break;
        vTaskDelay(pdMS_TO_TICKS(50));
    } while (esp_timer_get_time() < deadline);
    if (status.streams) {
        ESP_LOGE(TAG, "existing producers did not close; test not started");
        vTaskDelete(NULL);
        return;
    }
    for (unsigned i = 0; i < 256; ++i) {
        s_wave[i] = (int16_t)(1200.0f * sinf(6.28318530718f * i / 256.0f));
    }
    for (unsigned i = 0; i < TEST_LANES; ++i) {
        if (task_create_psram_stack(tone_task, "audio_tone", 4096, (void *)(uintptr_t)i,
                                    4, NULL, 0) != pdPASS) {
            atomic_fetch_or(&s_failed, 1u << i);
            atomic_fetch_or(&s_finished, 1u << i);
        }
    }
    ESP_LOGW(TAG, "four PCM producers: 8k/16k mono + 44.1k/48k stereo; audible for 20s");
    for (unsigned second = 0; second < 20; ++second) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (second == 4 || second == 11) pod_audio_beep(880, 120);
        if (second == 7) atomic_store(&s_stop[0], true);
        pod_audio_system_status(&status);
        ESP_LOGI(TAG, "t=%u route=%d rate=%u streams=%u blocked=%d CPU=%u internal=%u largest=%u",
                 second + 1, (int)status.route, (unsigned)status.sample_rate,
                 status.streams, status.media_blocked,
                 (unsigned)(esp_clk_cpu_freq() / 1000000),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        if (status.shutting_down) break;
    }
    for (unsigned i = 0; i < TEST_LANES; ++i) atomic_store(&s_stop[i], true);
    deadline = esp_timer_get_time() + 4000000;
    while (atomic_load(&s_finished) != 0x0fu && esp_timer_get_time() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    unsigned delivered = 0;
    for (unsigned i = 0; i < TEST_LANES; ++i) {
        if ((atomic_load(&s_finished) & (1u << i)) && s_submitted[i] >= s_rates[i] * 2u) {
            delivered |= 1u << i;
        }
    }
    ESP_LOGI(TAG, "result: finished=0x%x errors=0x%x delivered_over_2s=0x%x (listening still required)",
             atomic_load(&s_finished), atomic_load(&s_failed), delivered);
    vTaskDelete(NULL);
}

void audio_selftest_start(void)
{
    if (atomic_exchange(&s_started, true)) return;
    if (task_create_psram_stack(test_task, "audio_test", 4096, NULL, 3, NULL, 0) != pdPASS) {
        ESP_LOGE(TAG, "test task allocation failed");
    }
}
#endif
