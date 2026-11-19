/**
 * @file pod_audio.h
 * @brief 声音统一接口（I2S1 + CS43131，懒加载）
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define POD_AUDIO_VOLUME_MIN 0
#define POD_AUDIO_VOLUME_MAX 30

typedef struct {
    bool playing;
    bool paused;
    uint32_t position_s;
    uint32_t duration_s;
    uint8_t volume;      /* 0..30 */
} pod_audio_status_t;

/** 首次使用时初始化 I2S/DAC/输出任务（幂等）。 */
esp_err_t pod_audio_init(void);
bool pod_audio_ready(void);

/** 音量 0..30（0 = 静音）。会写入 config_store 延迟落盘。 */
esp_err_t pod_audio_set_volume(uint8_t level);
uint8_t pod_audio_volume(void);

/** 合成提示音（正弦）。 */
esp_err_t pod_audio_beep(uint16_t hz, uint16_t ms);

/** 播放文件（mp3/flac/ogg，异步，需已在播放器上下文中）。 */
esp_err_t pod_audio_play(const char *path);
void pod_audio_pause(void);
void pod_audio_resume(void);
void pod_audio_stop(void);
void pod_audio_next(void);
void pod_audio_prev(void);

void pod_audio_status(pod_audio_status_t *out);

#ifdef __cplusplus
}
#endif
