#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define AUDIO_RESAMPLER_TAPS 32
/* LCM of supported rates preserves fractional phase across output-clock changes. */
#define AUDIO_RESAMPLER_CLOCK 14112000u

typedef struct {
    uint32_t input_rate, output_rate;
    unsigned channels, phases;
    uint32_t phase_ticks, phase_offset, fraction, step;
    float *coefficients;
    float history[2][AUDIO_RESAMPLER_TAPS * 2];
    unsigned head;
    uint64_t position;
    uint64_t loaded;
    uint64_t consumed;
    uint64_t end;
    bool eof, filtered, finished;
} audio_resampler_t;

typedef struct {
    size_t consumed;
    size_t produced;
} audio_resampler_result_t;

bool audio_resampler_valid_rate(uint32_t rate);
esp_err_t audio_resampler_init(audio_resampler_t *rs, uint32_t input_rate,
                               uint32_t output_rate, unsigned channels);
void audio_resampler_deinit(audio_resampler_t *rs);
/* Preallocated coefficients make rate changes allocation-free; history stays intact. */
esp_err_t audio_resampler_set_rate(audio_resampler_t *rs, uint32_t output_rate);
void audio_resampler_reset(audio_resampler_t *rs);
void audio_resampler_eof(audio_resampler_t *rs, uint64_t total_frames);
bool audio_resampler_drained(const audio_resampler_t *rs);
bool audio_resampler_pending(const audio_resampler_t *rs);
/* Retain unconsumed input; zero input can still emit fractional samples or FIR tail. */
audio_resampler_result_t audio_resampler_process(audio_resampler_t *rs,
    const int16_t *input, size_t frames, float *output, size_t out_cap);
