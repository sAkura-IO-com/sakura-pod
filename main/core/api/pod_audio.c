#include "core/api/pod_audio.h"

#include <stdatomic.h>
#include <string.h>

#include "core/audio/audio_service.h"
#include "core/hardware/audio/mp3_player.h"
#include "core/storage/config_store.h"

static atomic_bool s_ready;

esp_err_t pod_audio_init(void)
{
    if (atomic_load(&s_ready)) return ESP_OK;
    bool boot_pending = config_store_get_bool("radio_bt", false) &&
                        !config_store_get_bool("radio_wifi", false);
    esp_err_t err = audio_service_init(config_store_get_volume(), boot_pending);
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

esp_err_t pod_audio_stream_write(pod_audio_stream_t stream, const int16_t *pcm,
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
