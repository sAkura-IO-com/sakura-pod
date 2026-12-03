#include "core/api/pod_audio.h"

#include <stdatomic.h>
#include <string.h>

#include "core/audio/audio_service.h"
#include "core/hardware/audio/audio.h"
#include "core/hardware/audio/cs43131.h"
#include "core/hardware/audio/eq.h"
#include "core/hardware/audio/mp3_player.h"
#include "core/storage/config_store.h"

static atomic_bool s_ready;

esp_err_t pod_audio_init(void)
{
    if (atomic_load(&s_ready)) return ESP_OK;
    audio_set_volume_unlock(config_store_get_volume_unlock());
    cs43131_set_pcm_filter((cs43131_filter_t)config_store_get_dac_filter());
    eq_preset_t preset;
    if (config_store_get_eq(NULL, 0, &preset)) {
        eq_apply(&preset);
    } else {
        eq_apply(NULL);
    }
    esp_err_t err = audio_service_init(config_store_get_volume());
    if (err == ESP_OK) atomic_store(&s_ready, true);
    return err;
}

bool pod_audio_ready(void) { return atomic_load(&s_ready); }

esp_err_t pod_audio_set_volume(uint8_t level)
{
    esp_err_t err = pod_audio_init();
    return err == ESP_OK ? audio_service_set_volume(level) : err;
}

uint8_t pod_audio_volume(void)
{
    return pod_audio_ready() ? audio_service_volume() : config_store_get_volume();
}

esp_err_t pod_audio_beep_ex(uint16_t hz, uint16_t ms, bool decay)
{
    esp_err_t err = pod_audio_init();
    return err == ESP_OK ? audio_service_beep(hz, ms, decay) : err;
}

esp_err_t pod_audio_beep(uint16_t hz, uint16_t ms)
{
    return pod_audio_beep_ex(hz, ms, true);
}

esp_err_t pod_audio_stream_open(const pod_audio_stream_config_t *config, pod_audio_stream_t *stream)
{
    esp_err_t err = pod_audio_init();
    return err == ESP_OK ? audio_service_open(config, stream) : err;
}

esp_err_t pod_audio_stream_write(pod_audio_stream_t stream, const float *pcm,
                                  size_t frames, uint32_t timeout_ms, size_t *written)
{
    return audio_service_write(stream, pcm, frames, timeout_ms, written);
}

esp_err_t pod_audio_stream_pause(pod_audio_stream_t stream) { return audio_service_pause(stream); }
uint32_t pod_audio_intent_epoch(void) { return audio_service_intent_epoch(); }
esp_err_t pod_audio_stream_resume_at(pod_audio_stream_t stream, uint32_t epoch)
{
    return audio_service_resume_at(stream, epoch);
}
esp_err_t pod_audio_stream_resume(pod_audio_stream_t stream) { return audio_service_resume(stream); }
esp_err_t pod_audio_stream_flush(pod_audio_stream_t stream) { return audio_service_flush(stream); }
esp_err_t pod_audio_stream_drain(pod_audio_stream_t stream, uint32_t timeout_ms)
{
    return audio_service_drain(stream, timeout_ms);
}
esp_err_t pod_audio_stream_close(pod_audio_stream_t stream) { return audio_service_close(stream); }
esp_err_t pod_audio_stream_set_gain(pod_audio_stream_t stream, uint16_t gain_q15)
{
    return audio_service_gain(stream, gain_q15);
}
esp_err_t pod_audio_stream_get_status(pod_audio_stream_t stream, pod_audio_stream_status_t *status)
{
    return audio_service_stream_status(stream, status);
}
void pod_audio_system_status(pod_audio_system_status_t *status) { audio_service_status(status); }

pod_audio_session_t pod_audio_session_register(pod_audio_session_cb_t callback, void *context)
{
    if (pod_audio_init() != ESP_OK) return 0;
    return audio_service_session_register(callback, context);
}
void pod_audio_session_unregister(pod_audio_session_t session) { audio_service_session_unregister(session); }
esp_err_t pod_audio_session_activate_at(pod_audio_session_t session, uint32_t epoch)
{
    return audio_service_session_activate_at(session, epoch);
}
esp_err_t pod_audio_session_activate(pod_audio_session_t session)
{
    return audio_service_session_activate(session);
}
void pod_audio_session_set_state(pod_audio_session_t session, bool playing)
{
    audio_service_session_set_state(session, playing);
}
void pod_audio_media_command(audio_command_t command) { audio_service_session_command(command); }
void pod_audio_pause_all(void) { audio_service_interrupt(); }
bool pod_audio_media_blocked(void) { return audio_service_media_blocked(); }
void pod_audio_set_fade(uint16_t gain_q15) { audio_service_set_fade(gain_q15); }
esp_err_t pod_audio_shutdown(uint32_t timeout_ms) { return audio_service_shutdown(timeout_ms); }
esp_err_t pod_audio_recover_after_failed_shutdown(void)
{
    return audio_service_recover_after_failed_shutdown();
}

esp_err_t pod_audio_play(const char *path)
{
    if (!path || !*path) return ESP_ERR_INVALID_ARG;
    esp_err_t err = pod_audio_init();
    return err == ESP_OK ? mp3_player_play(path) : err;
}
void pod_audio_pause(void) { pod_audio_media_command(AUDIO_COMMAND_PAUSE); }
void pod_audio_resume(void) { pod_audio_media_command(AUDIO_COMMAND_PLAY); }
void pod_audio_stop(void) { pod_audio_media_command(AUDIO_COMMAND_STOP); }
void pod_audio_next(void) { pod_audio_media_command(AUDIO_COMMAND_NEXT); }
void pod_audio_prev(void) { pod_audio_media_command(AUDIO_COMMAND_PREVIOUS); }

void pod_audio_status(pod_audio_status_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->volume = pod_audio_volume();
    if (!pod_audio_ready()) return;
    mp3_player_state_t state = mp3_player_get_state();
    out->playing = state == MP3_STATE_PLAYING;
    out->paused = state == MP3_STATE_PAUSED;
    out->position_s = mp3_player_get_position_s();
    out->duration_s = mp3_player_get_duration_s();
}

void pod_audio_set_volume_unlock(bool unlock)
{
    config_store_set_volume_unlock(unlock);
    audio_set_volume_unlock(unlock);
}

bool pod_audio_get_volume_unlock(void)
{
    return config_store_get_volume_unlock();
}

esp_err_t pod_audio_set_dac_filter(uint8_t filter)
{
    esp_err_t err = cs43131_set_pcm_filter((cs43131_filter_t)filter);
    if (err == ESP_OK || err == ESP_ERR_NOT_FOUND) {
        config_store_set_dac_filter(filter);
        return ESP_OK;
    }
    return err;
}

uint8_t pod_audio_get_dac_filter(void)
{
    return config_store_get_dac_filter();
}

void pod_audio_set_replay_gain_enabled(bool on)
{
    config_store_set_replay_gain(on);
    if (!on) {
        audio_set_replay_gain(AUDIO_REPLAY_GAIN_UNITY);
    }
}

bool pod_audio_get_replay_gain_enabled(void)
{
    return config_store_get_replay_gain();
}

int pod_audio_scan_eq(char (*names)[64], int max)
{
    return eq_scan_files(names, max);
}

int pod_audio_apply_eq(const char *name)
{
    if (name == NULL || name[0] == '\0') {
        eq_apply(NULL);
        config_store_set_eq(NULL, NULL);
        return EQ_PARSE_OK;
    }
    eq_preset_t preset;
    int rc = eq_parse_named(name, &preset);
    if (rc == EQ_PARSE_OK) {
        eq_apply(&preset);
        config_store_set_eq(name, &preset);
    }
    return rc;
}

bool pod_audio_get_eq_name(char *out, size_t len)
{
    return config_store_get_eq(out, len, NULL);
}

void pod_audio_get_eq_preset(eq_preset_t *out)
{
    if (out == NULL) return;
    eq_preset_t cur = {0};
    eq_get_active(&cur);
    if (cur.band_count == EQ_MAX_BANDS) {
        *out = cur;
    } else if (config_store_get_eq(NULL, 0, &cur) && cur.band_count == EQ_MAX_BANDS) {
        *out = cur;
    } else {
        eq_init_flat_preset(out);
    }
}

void pod_audio_preview_eq(const eq_preset_t *preset)
{
    eq_apply_live(preset);
}

void pod_audio_restore_saved_eq(void)
{
    eq_preset_t preset;
    if (config_store_get_eq(NULL, 0, &preset)) {
        eq_apply_live(&preset);
    } else {
        eq_apply_live(NULL);
    }
}

int pod_audio_builtin_eq_count(void) { return eq_builtin_count(); }
const char *pod_audio_builtin_eq_name(int idx) { return eq_builtin_name(idx); }

void pod_audio_apply_builtin_eq(int idx)
{
    eq_preset_t preset;
    if (eq_builtin_get(idx, &preset)) {
        eq_apply(&preset);
        config_store_set_eq(eq_builtin_name(idx), &preset);
    }
}

int pod_audio_custom_eq_count(void) { return CONFIG_STORE_EQ_CUSTOM_SLOTS; }

bool pod_audio_get_custom_eq(int slot, eq_preset_t *out)
{
    return config_store_get_custom_eq(slot, out);
}

void pod_audio_apply_custom_eq(int slot)
{
    eq_preset_t preset;
    if (config_store_get_custom_eq(slot, &preset)) {
        char name[32];
        snprintf(name, sizeof(name), "自定义 %d", slot + 1);
        eq_apply(&preset);
        config_store_set_eq(name, &preset);
    }
}

void pod_audio_save_custom_eq(int slot, const eq_preset_t *preset)
{
    if (slot < 0 || slot >= CONFIG_STORE_EQ_CUSTOM_SLOTS || preset == NULL) return;
    char name[32];
    snprintf(name, sizeof(name), "自定义 %d", slot + 1);
    config_store_set_custom_eq(slot, preset);
    eq_apply_live(preset);
    config_store_set_eq(name, preset);
}

void pod_audio_set_skip_silence(bool on)
{
    config_store_set_skip_silence(on);
}

bool pod_audio_get_skip_silence(void)
{
    return config_store_get_skip_silence();
}
