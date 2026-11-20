#pragma once

#include "core/audio/audio_types.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool connected;
    bool configured;
    bool streaming;
    bool absolute_volume;
    uint32_t sample_rate;
    uint8_t channels;
    uint32_t generation;
} audio_bt_status_t;

typedef struct {
    uint32_t epoch;
    uint64_t consumed_frames;
} audio_bt_progress_t;

/* All callbacks are bounded/nonblocking; progress is one consistent PCM snapshot. */
typedef struct {
    void (*request_stream)(bool active);
    /* Epoch mismatch returns INVALID_STATE with zero accepted frames. */
    esp_err_t (*write)(const int16_t *stereo, size_t frames,
                       uint32_t expected_epoch, size_t *written);
    /* Every buffer discard (including SDK flush/SUSPEND) advances the PCM epoch. */
    uint32_t (*flush)(void);
    void (*progress)(audio_bt_progress_t *snapshot);
    void (*set_volume)(uint8_t volume);
    uint32_t (*buffered_frames)(void);
} audio_bt_sink_t;

esp_err_t audio_service_init(uint8_t volume, bool boot_pending);
void audio_service_register_bt(const audio_bt_sink_t *sink);
void audio_service_bt_update(const audio_bt_status_t *status);
void audio_service_remote_volume(uint8_t volume);
void audio_service_boot_resolved(bool bluetooth_available);
esp_err_t audio_service_prepare_radio(uint32_t timeout_ms);
void audio_service_radio_ready(void);
void audio_service_interrupt(void);
bool audio_service_media_blocked(void);
bool audio_service_needs_performance(void);
/* Finite total deadline; rejects control callbacks and callers owning an open stream. */
esp_err_t audio_service_shutdown(uint32_t timeout_ms);

esp_err_t audio_service_open(const audio_stream_config_t *config, audio_stream_t *stream);
esp_err_t audio_service_write(audio_stream_t stream, const int16_t *pcm,
                              size_t frames, uint32_t timeout_ms, size_t *written);
esp_err_t audio_service_pause(audio_stream_t stream);
uint32_t audio_service_intent_epoch(void);
esp_err_t audio_service_resume_at(audio_stream_t stream, uint32_t epoch);
/* Synchronous conveniences capture the current epoch; not for queued work. */
esp_err_t audio_service_resume(audio_stream_t stream);
esp_err_t audio_service_flush(audio_stream_t stream);
esp_err_t audio_service_drain(audio_stream_t stream, uint32_t timeout_ms);
esp_err_t audio_service_close(audio_stream_t stream);
esp_err_t audio_service_gain(audio_stream_t stream, uint16_t gain_q15);
esp_err_t audio_service_stream_status(audio_stream_t stream, audio_stream_status_t *status);

esp_err_t audio_service_beep(uint16_t hz, uint16_t ms, bool decay);
esp_err_t audio_service_set_volume(uint8_t volume);
uint8_t audio_service_volume(void);
void audio_service_set_fade(uint16_t gain_q15);
void audio_service_status(audio_system_status_t *status);

audio_session_t audio_service_session_register(audio_session_cb_t callback, void *context);
void audio_service_session_unregister(audio_session_t session);
esp_err_t audio_service_session_activate_at(audio_session_t session, uint32_t epoch);
esp_err_t audio_service_session_activate(audio_session_t session);
void audio_service_session_command(audio_command_t command);
void audio_service_session_set_state(audio_session_t session, bool playing);

#ifdef __cplusplus
}
#endif
