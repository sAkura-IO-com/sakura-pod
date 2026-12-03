#include "sdkconfig.h"
#if CONFIG_POD_AUDIO_SELFTEST

#include "core/diag/audio_selftest.h"
#include "core/api/pod.h"
#include "core/audio_decoders/audio_codec_registry.h"
#include "core/hardware/audio/audio.h"
#include "core/hardware/audio/cs43131.h"
#include "core/hardware/audio/eq.h"
#include "core/hardware/audio/mp3_player.h"
#include "core/music/tag_reader.h"
#include "core/utils/task_psram.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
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
static float s_wave[256];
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
    float *pcm = heap_caps_malloc(TEST_FRAMES * channels * sizeof(*pcm),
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
            float sample = s_wave[phase >> 24];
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

static bool write_test_wav_24k96(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    const uint32_t sr = 96000, frames = 1024;
    const uint16_t ch = 2, bps = 24, align = ch * (bps / 8);
    const uint32_t data_sz = frames * align, riff_sz = 36 + data_sz;
    const uint32_t byte_rate = sr * align;
    uint8_t hdr[44] = {
        'R','I','F','F', riff_sz&0xff,(riff_sz>>8)&0xff,(riff_sz>>16)&0xff,(riff_sz>>24)&0xff,
        'W','A','V','E','f','m','t',' ', 16,0,0,0, 1,0, ch,0,
        sr&0xff,(sr>>8)&0xff,(sr>>16)&0xff,(sr>>24)&0xff,
        byte_rate&0xff,(byte_rate>>8)&0xff,(byte_rate>>16)&0xff,(byte_rate>>24)&0xff,
        align,0, bps,0, 'd','a','t','a',
        data_sz&0xff,(data_sz>>8)&0xff,(data_sz>>16)&0xff,(data_sz>>24)&0xff
    };
    fwrite(hdr, 1, 44, f);
    for (uint32_t i = 0; i < frames; i++) {
        int32_t v = (i == 0) ? 0x123456 : ((i % 2) ? 0x200000 : -0x200000);
        uint8_t s[6] = { v&0xff,(v>>8)&0xff,(v>>16)&0xff, v&0xff,(v>>8)&0xff,(v>>16)&0xff };
        fwrite(s, 1, 6, f);
    }
    fclose(f);
    return true;
}

static bool write_test_wav_f32(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    const uint32_t sr = 48000, frames = 512;
    const uint16_t ch = 2, bps = 32, align = ch * 4;
    const uint32_t data_sz = frames * align, riff_sz = 36 + data_sz;
    const uint32_t byte_rate = sr * align;
    uint8_t hdr[44] = {
        'R','I','F','F', riff_sz&0xff,(riff_sz>>8)&0xff,(riff_sz>>16)&0xff,(riff_sz>>24)&0xff,
        'W','A','V','E','f','m','t',' ', 16,0,0,0, 3,0, ch,0,
        sr&0xff,(sr>>8)&0xff,(sr>>16)&0xff,(sr>>24)&0xff,
        byte_rate&0xff,(byte_rate>>8)&0xff,(byte_rate>>16)&0xff,(byte_rate>>24)&0xff,
        align,0, bps,0, 'd','a','t','a',
        data_sz&0xff,(data_sz>>8)&0xff,(data_sz>>16)&0xff,(data_sz>>24)&0xff
    };
    fwrite(hdr, 1, 44, f);
    float s[2] = { 0.25f, -0.25f };
    for (uint32_t i = 0; i < frames; i++) fwrite(s, sizeof(float), 2, f);
    fclose(f);
    return true;
}

static bool write_test_aac(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    static const uint8_t pkt[13] = {
        0xFF, 0xF1, 0x4C, 0x80, 0x01, 0xBF, 0xFC,
        0x21, 0x10, 0x04, 0x60, 0x8C, 0x1C
    };
    for (int i = 0; i < 4; i++) fwrite(pkt, 1, sizeof(pkt), f);
    fclose(f);
    return true;
}

static bool write_test_mp3_rg(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    const char *desc = "REPLAYGAIN_TRACK_GAIN";
    const char *val = "-6.02 dB";
    uint8_t txxx[64];
    size_t tp = 0;
    txxx[tp++] = 0; /* latin1 */
    memcpy(txxx + tp, desc, strlen(desc) + 1); tp += strlen(desc) + 1;
    memcpy(txxx + tp, val, strlen(val) + 1); tp += strlen(val) + 1;
    uint32_t body = 10 + (uint32_t)tp;
    uint8_t id3[10] = { 'I','D','3', 3, 0, 0, 0, 0, 0, (uint8_t)body };
    uint8_t fh[10] = { 'T','X','X','X', 0, 0, 0, (uint8_t)tp, 0, 0 };
    fwrite(id3, 1, 10, f);
    fwrite(fh, 1, 10, f);
    fwrite(txxx, 1, tp, f);
    fclose(f);
    return true;
}

static void run_feature_verification(void)
{
    int pass = 0, fail = 0;
    char err[128] = "";
    float *buf = heap_caps_malloc(512 * 2 * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    /* 1. WAV 24bit 96kHz */
    const char *wav24 = "/sdcard/_test_96k24.wav";
    if (write_test_wav_24k96(wav24)) {
        audio_codec_t *c = audio_codec_open(wav24, err, sizeof(err));
        int n = c ? audio_codec_read(c, buf, 512) : -1;
        float expected = (float)0x123456 / 8388608.0f;
        bool ok = c && audio_codec_sample_rate(c) == 96000 && audio_codec_channels(c) == 2 &&
                  n == 512 && fabsf(buf[0] - expected) < 1e-6f;
        ESP_LOGI(TAG, "[TEST] WAV 24bit/96kHz: %s (sr=%u n=%d diff=%.2e)",
                 ok ? "PASS" : "FAIL", c ? (unsigned)audio_codec_sample_rate(c) : 0, n,
                 ok ? fabsf(buf[0] - expected) : 1.0f);
        if (c) audio_codec_close(c);
        remove(wav24);
        if (ok) pass++; else fail++;
    } else { ESP_LOGE(TAG, "[TEST] WAV 24bit/96kHz: FAIL (sd write)"); fail++; }

    /* 2. WAV float32 */
    const char *wavf = "/sdcard/_test_f32.wav";
    if (write_test_wav_f32(wavf)) {
        audio_codec_t *c = audio_codec_open(wavf, err, sizeof(err));
        int n = c ? audio_codec_read(c, buf, 512) : -1;
        bool ok = c && audio_codec_sample_rate(c) == 48000 && n == 512 &&
                  fabsf(buf[0] - 0.25f) < 1e-6f && fabsf(buf[1] + 0.25f) < 1e-6f;
        ESP_LOGI(TAG, "[TEST] WAV float32: %s", ok ? "PASS" : "FAIL");
        if (c) audio_codec_close(c);
        remove(wavf);
        if (ok) pass++; else fail++;
    } else { fail++; }

    /* 3. AAC ADTS */
    const char *aacp = "/sdcard/_test_adts.aac";
    if (write_test_aac(aacp)) {
        audio_codec_t *c = audio_codec_open(aacp, err, sizeof(err));
        int n = c ? audio_codec_read(c, buf, 512) : -1;
        bool ok = c && audio_codec_sample_rate(c) == 48000 && audio_codec_channels(c) == 2 && n > 0;
        ESP_LOGI(TAG, "[TEST] AAC ADTS: %s (sr=%u n=%d err=%s)",
                 ok ? "PASS" : "FAIL", c ? (unsigned)audio_codec_sample_rate(c) : 0, n, err);
        if (c) audio_codec_close(c);
        remove(aacp);
        if (ok) pass++; else fail++;
    } else { fail++; }

    /* 4. 10-band PeakEQ */
    const char *eqp = "/sdcard/_test_10band.eq";
    FILE *ef = fopen(eqp, "w");
    if (ef) {
        fprintf(ef, "0.8\n32,1.0,3.0\n64,1.0,2.0\n125,1.0,1.0\n250,1.0,0.0\n"
                    "500,1.0,-1.0\n1000,1.0,-2.0\n2000,1.0,1.0\n4000,1.0,2.0\n"
                    "8000,1.0,3.0\n16000,1.0,1.5\n");
        fclose(ef);
        eq_preset_t preset;
        int rc = eq_parse_file(eqp, &preset);
        bool ok = (rc == EQ_PARSE_OK && preset.band_count == 10);
        if (ok) {
            eq_apply(&preset);
            eq_notify_sample_rate(96000);
            eq_runtime_t rt = {0};
            eq_snapshot(&rt);
            float out1 = eq_process_sample(&rt, 0, 0.5f);
            float saved_x1 = rt.bands[0][0].x1;
            preset.bands[0].gain_db = 6.0f;
            eq_apply_live(&preset);
            eq_snapshot(&rt);
            bool live_kept = (rt.bands[0][0].x1 == saved_x1 && fabsf(saved_x1 - 0.5f * preset.preamp) < 1e-5f);
            float out2 = eq_process_sample(&rt, 0, 0.25f);
            eq_preset_t bi = {0};
            bool bi_ok = (eq_builtin_count() >= 7 && eq_builtin_get(1, &bi) && bi.band_count == 10);
            ok = (rt.band_count == 10 && isfinite(out1) && isfinite(out2) && live_kept && bi_ok);
            eq_apply(NULL);
        }
        remove(eqp);
        ESP_LOGI(TAG, "[TEST] 10-band EQ: %s (rc=%d bands=%u)", ok ? "PASS" : "FAIL", rc, preset.band_count);
        if (ok) pass++; else fail++;
    } else { fail++; }

    /* 5. ReplayGain tag */
    const char *rgp = "/sdcard/_test_rg.mp3";
    if (write_test_mp3_rg(rgp)) {
        uint32_t q16 = tag_reader_read_replay_gain(rgp);
        bool ok = (q16 > 31000 && q16 < 34500); /* -6.02dB ~= 0.5 * 65536 = 32768 */
        audio_set_replay_gain(q16);
        audio_set_replay_gain(AUDIO_REPLAY_GAIN_UNITY);
        remove(rgp);
        ESP_LOGI(TAG, "[TEST] ReplayGain ID3: %s (q16=%u)", ok ? "PASS" : "FAIL", (unsigned)q16);
        if (ok) pass++; else fail++;
    } else { fail++; }

    /* 6. 88.2k & 96k stream output + CS43131 5 filters + Volume Unlock */
    const uint32_t hi_rates[2] = { 88200, 96000 };
    for (int r = 0; r < 2; r++) {
        pod_audio_stream_config_t cfg = { .sample_rate = hi_rates[r], .channels = 2, .usage = AUDIO_USAGE_MEDIA };
        pod_audio_stream_t st = AUDIO_STREAM_INVALID;
        esp_err_t e = pod_audio_stream_open(&cfg, &st);
        if (e == ESP_OK) {
            for (int i = 0; i < 512 * 2; i++) buf[i] = 0.02f * sinf(0.1f * i);
            size_t wr = 0;
            e = pod_audio_stream_write(st, buf, 512, 200, &wr);
            if (e == ESP_OK) e = pod_audio_stream_drain(st, 500);
            pod_audio_stream_close(st);
        }
        bool ok = (e == ESP_OK);
        ESP_LOGI(TAG, "[TEST] Hi-Res %uHz output: %s (%s)", (unsigned)hi_rates[r], ok ? "PASS" : "FAIL", esp_err_to_name(e));
        if (ok) pass++; else fail++;
    }

    static const cs43131_filter_t flts[5] = {
        CS43131_FILTER_FAST_LL, CS43131_FILTER_FAST_PC, CS43131_FILTER_SLOW_LL,
        CS43131_FILTER_SLOW_PC, CS43131_FILTER_NOS
    };
    bool flt_ok = true;
    for (int i = 0; i < 5; i++) {
        if (cs43131_set_pcm_filter(flts[i]) != ESP_OK) flt_ok = false;
    }
    cs43131_set_pcm_filter(CS43131_FILTER_FAST_LL);
    ESP_LOGI(TAG, "[TEST] CS43131 5 filters: %s", flt_ok ? "PASS" : "FAIL");
    if (flt_ok) pass++; else fail++;

    audio_set_volume_unlock(true);
    bool unl_ok = audio_get_volume_unlock();
    audio_set_volume_unlock(false);
    unl_ok = unl_ok && !audio_get_volume_unlock();
    ESP_LOGI(TAG, "[TEST] Volume unlock: %s", unl_ok ? "PASS" : "FAIL");
    if (unl_ok) pass++; else fail++;

    /* 7. Pop-free CS43131 power-off & re-init */
    audio_wired_power_off();
    esp_err_t re_err = audio_wired_start(48000, pod_audio_volume());
    bool pwr_ok = (re_err == ESP_OK);
    audio_wired_stop();
    ESP_LOGI(TAG, "[TEST] Pop-free power-off & reinit: %s (%s)", pwr_ok ? "PASS" : "FAIL", esp_err_to_name(re_err));
    if (pwr_ok) pass++; else fail++;

    /* 8. Gapless silence skip: 1.5s lead silence + 0.3s tone + 0.3s mid silence + 0.3s tone + 1.5s trail silence = 3.9s file */
    const char *gapp = "/sdcard/_test_gapless.wav";
    FILE *gf = fopen(gapp, "wb");
    if (gf) {
        const uint32_t sr = 48000, frames = 39 * (sr / 10);
        const uint16_t ch = 2, bps = 16, align = 4;
        const uint32_t data_sz = frames * align, riff_sz = 36 + data_sz, byte_rate = sr * align;
        uint8_t hdr[44] = {
            'R','I','F','F', riff_sz&0xff,(riff_sz>>8)&0xff,(riff_sz>>16)&0xff,(riff_sz>>24)&0xff,
            'W','A','V','E','f','m','t',' ', 16,0,0,0, 1,0, ch,0,
            sr&0xff,(sr>>8)&0xff,(sr>>16)&0xff,(sr>>24)&0xff,
            byte_rate&0xff,(byte_rate>>8)&0xff,(byte_rate>>16)&0xff,(byte_rate>>24)&0xff,
            align,0, bps,0, 'd','a','t','a',
            data_sz&0xff,(data_sz>>8)&0xff,(data_sz>>16)&0xff,(data_sz>>24)&0xff
        };
        fwrite(hdr, 1, 44, gf);
        int16_t z[2] = {0, 0};
        for (uint32_t i = 0; i < 15 * (sr / 10); i++) fwrite(z, 2, 2, gf);
        for (uint32_t i = 0; i < 3 * (sr / 10); i++) {
            int16_t s[2] = { (int16_t)(4000.0f * sinf(0.1f * i)), (int16_t)(4000.0f * sinf(0.1f * i)) };
            fwrite(s, 2, 2, gf);
        }
        for (uint32_t i = 0; i < 3 * (sr / 10); i++) fwrite(z, 2, 2, gf);
        for (uint32_t i = 0; i < 3 * (sr / 10); i++) {
            int16_t s[2] = { (int16_t)(4000.0f * sinf(0.1f * i)), (int16_t)(4000.0f * sinf(0.1f * i)) };
            fwrite(s, 2, 2, gf);
        }
        for (uint32_t i = 0; i < 15 * (sr / 10); i++) fwrite(z, 2, 2, gf);
        fclose(gf);

        int64_t t0 = esp_timer_get_time();
        esp_err_t pe = mp3_player_play(gapp);
        mp3_player_wait_stopped(5000);
        int64_t elapsed_ms = (esp_timer_get_time() - t0) / 1000;
        remove(gapp);
        /* 3.9s file with 3.0s silence should finish in ~0.8s..1.6s */
        bool gap_ok = (pe == ESP_OK && elapsed_ms >= 700 && elapsed_ms <= 2000);
        ESP_LOGI(TAG, "[TEST] Gapless silence skip: %s (elapsed=%lld ms for 3900ms file)",
                 gap_ok ? "PASS" : "FAIL", (long long)elapsed_ms);
        if (gap_ok) pass++; else fail++;
    } else { fail++; }

    free(buf);
    ESP_LOGW(TAG, "=== FEATURE VERIFICATION SUMMARY: PASS=%d FAIL=%d ===", pass, fail);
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
    run_feature_verification();
    for (unsigned i = 0; i < 256; ++i) {
        s_wave[i] = (1200.0f / 32768.0f) * sinf(6.28318530718f * i / 256.0f);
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
