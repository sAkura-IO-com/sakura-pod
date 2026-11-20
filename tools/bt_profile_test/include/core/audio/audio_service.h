#pragma once
/* Host stub of core/audio/audio_service.h: types copied verbatim from the real
 * header; only the surface used by bt_audio_profile.c is declared. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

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

typedef struct {
    void (*request_stream)(bool active);
    esp_err_t (*write)(const int16_t *stereo, size_t frames,
                       uint32_t expected_epoch, size_t *written);
    uint32_t (*flush)(void);
    void (*progress)(audio_bt_progress_t *snapshot);
    void (*set_volume)(uint8_t volume);
    uint32_t (*buffered_frames)(void);
} audio_bt_sink_t;

typedef enum {
    AUDIO_COMMAND_PLAY = 0,
    AUDIO_COMMAND_PAUSE,
    AUDIO_COMMAND_STOP,
    AUDIO_COMMAND_NEXT,
    AUDIO_COMMAND_PREVIOUS,
} audio_command_t;

void audio_service_register_bt(const audio_bt_sink_t *sink);
void audio_service_bt_update(const audio_bt_status_t *status);
void audio_service_interrupt(void);
uint8_t audio_service_volume(void);
void audio_service_remote_volume(uint8_t volume);
void audio_service_session_command(audio_command_t command);