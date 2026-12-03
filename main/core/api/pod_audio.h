#pragma once

#include "core/audio/audio_types.h"
#include "core/hardware/audio/eq.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define POD_AUDIO_VOLUME_MIN 0
#define POD_AUDIO_VOLUME_MAX 30

typedef audio_stream_t pod_audio_stream_t;
typedef audio_stream_config_t pod_audio_stream_config_t;
typedef audio_stream_status_t pod_audio_stream_status_t;
typedef audio_system_status_t pod_audio_system_status_t;
typedef audio_session_t pod_audio_session_t;
typedef audio_session_cb_t pod_audio_session_cb_t;
typedef audio_session_event_t pod_audio_session_event_t;

typedef struct {
    bool playing;
    bool paused;
    uint32_t position_s;
    uint32_t duration_s;
    uint8_t volume;
} pod_audio_status_t;

esp_err_t pod_audio_init(void);
bool pod_audio_ready(void);
esp_err_t pod_audio_set_volume(uint8_t level);
uint8_t pod_audio_volume(void);
esp_err_t pod_audio_beep(uint16_t hz, uint16_t ms);
esp_err_t pod_audio_beep_ex(uint16_t hz, uint16_t ms, bool decay);

esp_err_t pod_audio_stream_open(const pod_audio_stream_config_t *config, pod_audio_stream_t *stream);
/* PCM is copied; partial writes are reported. Total timeout: 0 polls, UINT32_MAX is invalid. */
esp_err_t pod_audio_stream_write(pod_audio_stream_t stream, const float *pcm,
                                  size_t frames, uint32_t timeout_ms, size_t *written);
esp_err_t pod_audio_stream_pause(pod_audio_stream_t stream);
uint32_t pod_audio_intent_epoch(void);
esp_err_t pod_audio_stream_resume_at(pod_audio_stream_t stream, uint32_t epoch);
/* Synchronous conveniences capture the current epoch; not for queued work. */
esp_err_t pod_audio_stream_resume(pod_audio_stream_t stream);
esp_err_t pod_audio_stream_flush(pod_audio_stream_t stream);
esp_err_t pod_audio_stream_drain(pod_audio_stream_t stream, uint32_t timeout_ms);
esp_err_t pod_audio_stream_close(pod_audio_stream_t stream);
esp_err_t pod_audio_stream_set_gain(pod_audio_stream_t stream, uint16_t gain_q15);
esp_err_t pod_audio_stream_get_status(pod_audio_stream_t stream, pod_audio_stream_status_t *status);
void pod_audio_system_status(pod_audio_system_status_t *status);

/* Session callbacks run without the audio lock; enqueue application work and return. */
pod_audio_session_t pod_audio_session_register(pod_audio_session_cb_t callback, void *context);
void pod_audio_session_unregister(pod_audio_session_t session);
esp_err_t pod_audio_session_activate_at(pod_audio_session_t session, uint32_t epoch);
esp_err_t pod_audio_session_activate(pod_audio_session_t session);
void pod_audio_session_set_state(pod_audio_session_t session, bool playing);
void pod_audio_media_command(audio_command_t command);
void pod_audio_pause_all(void);
bool pod_audio_media_blocked(void);
void pod_audio_set_fade(uint16_t gain_q15);
esp_err_t pod_audio_shutdown(uint32_t timeout_ms);
esp_err_t pod_audio_recover_after_failed_shutdown(void);

esp_err_t pod_audio_play(const char *path);
void pod_audio_pause(void);
void pod_audio_resume(void);
void pod_audio_stop(void);
void pod_audio_next(void);
void pod_audio_prev(void);
void pod_audio_status(pod_audio_status_t *out);

void pod_audio_set_volume_unlock(bool unlock);
bool pod_audio_get_volume_unlock(void);

esp_err_t pod_audio_set_dac_filter(uint8_t filter);
uint8_t pod_audio_get_dac_filter(void);

void pod_audio_set_replay_gain_enabled(bool on);
bool pod_audio_get_replay_gain_enabled(void);

int pod_audio_scan_eq(char (*names)[64], int max);
int pod_audio_apply_eq(const char *name);
bool pod_audio_get_eq_name(char *out, size_t len);
void pod_audio_get_eq_preset(eq_preset_t *out);
void pod_audio_preview_eq(const eq_preset_t *preset);
void pod_audio_restore_saved_eq(void);

int pod_audio_builtin_eq_count(void);
const char *pod_audio_builtin_eq_name(int idx);
void pod_audio_apply_builtin_eq(int idx);

int pod_audio_custom_eq_count(void);
bool pod_audio_get_custom_eq(int slot, eq_preset_t *out);
void pod_audio_apply_custom_eq(int slot);
void pod_audio_save_custom_eq(int slot, const eq_preset_t *preset);

void pod_audio_set_skip_silence(bool on);
bool pod_audio_get_skip_silence(void);

#ifdef __cplusplus
}
#endif
