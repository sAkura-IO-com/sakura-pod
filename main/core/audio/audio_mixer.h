#pragma once

#include "core/audio/audio_types.h"
#include "esp_err.h"

typedef struct audio_mixer audio_mixer_t;

typedef struct {
    bool active;
    bool paused;
    bool eof;
    bool drained;
    uint32_t sample_rate;
    audio_usage_t usage;
    size_t buffered_frames;
    uint64_t accepted_frames;
    uint64_t rendered_frames;
} audio_mixer_stream_state_t;

audio_mixer_t *audio_mixer_create(void);
void audio_mixer_destroy(audio_mixer_t *mixer);
esp_err_t audio_mixer_open(audio_mixer_t *mixer, unsigned slot, const audio_stream_config_t *config);
void audio_mixer_close(audio_mixer_t *mixer, unsigned slot);
size_t audio_mixer_write(audio_mixer_t *mixer, unsigned slot, const int16_t *pcm, size_t frames);
void audio_mixer_pause(audio_mixer_t *mixer, unsigned slot, bool paused);
void audio_mixer_flush(audio_mixer_t *mixer, unsigned slot);
void audio_mixer_eof(audio_mixer_t *mixer, unsigned slot);
void audio_mixer_gain(audio_mixer_t *mixer, unsigned slot, uint16_t gain_q15);
void audio_mixer_state(const audio_mixer_t *mixer, unsigned slot, audio_mixer_stream_state_t *state);
esp_err_t audio_mixer_set_rate(audio_mixer_t *mixer, uint32_t sample_rate);
uint32_t audio_mixer_rate(const audio_mixer_t *mixer);
uint32_t audio_mixer_preferred_rate(const audio_mixer_t *mixer);
bool audio_mixer_has_work(const audio_mixer_t *mixer);
bool audio_mixer_render(audio_mixer_t *mixer, int16_t *out, size_t frames,
                        uint64_t source_totals[AUDIO_STREAM_LIMIT]);
void audio_mixer_beep(audio_mixer_t *mixer, uint16_t hz, uint16_t ms, bool decay);
void audio_mixer_cancel_beep(audio_mixer_t *mixer);
void audio_mixer_set_fade(audio_mixer_t *mixer, uint16_t gain_q15);
