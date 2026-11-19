#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    AUDIO_DEC_UNKNOWN = 0,
    AUDIO_DEC_MP3,
    AUDIO_DEC_FLAC,
    AUDIO_DEC_OGG,
} audio_dec_type_t;

typedef struct audio_decoder audio_decoder_t;

/** 打开音频文件并创建流式解码器（不整文件读入内存） */
audio_decoder_t *audio_decoder_open(const char *path, char *err, size_t err_len);

/** 读取交织 16bit PCM */
int audio_decoder_read(audio_decoder_t *dec, int16_t *out, int max_frames);

uint32_t audio_decoder_sample_rate(const audio_decoder_t *dec);
uint32_t audio_decoder_channels(const audio_decoder_t *dec);
uint64_t audio_decoder_total_frames(const audio_decoder_t *dec);
const char *audio_decoder_type_name(const audio_decoder_t *dec);

/** 跳转到指定秒数（MP3/FLAC/OGG 均支持；MP3 首次 seek 可能扫描建索引） */
esp_err_t audio_decoder_seek(audio_decoder_t *dec, uint32_t seconds);

void audio_decoder_close(audio_decoder_t *dec);

#ifdef __cplusplus
}
#endif
