#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AUDIO_VOL_LEVEL_MUTE    0u
#define AUDIO_VOL_LEVEL_MIN     1u
#define AUDIO_VOL_LEVEL_MAX     30u
#define AUDIO_VOL_LEVEL_DEFAULT 16u
#define AUDIO_VOL_PERCENT_MIN   35u
#define AUDIO_VOL_PERCENT_MAX   85u

/* All sink operations belong to the single renderer, including getters. */
esp_err_t audio_wired_start(uint32_t sample_rate, uint8_t volume);
/* Retry the unchanged remainder after a partial write, including a pending half-frame. */
esp_err_t audio_wired_write(const int16_t *pcm, size_t frames,
                            uint32_t timeout_ms, size_t *written_frames);
void audio_wired_stop(void);
esp_err_t audio_wired_volume(uint8_t volume);
/* Conservative DMA confirmation after nine EOFs; not exact DAC presentation time. */
uint64_t audio_wired_completed_frames(void);
uint64_t audio_wired_submitted_frames(void);
bool audio_wired_ready(void);

#ifdef __cplusplus
}
#endif
