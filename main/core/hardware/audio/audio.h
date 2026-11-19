#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 音频播放 API（I2S 主机 + CS43131 DAC + PCM 播放） */

/** 采样率枚举（值即 Hz，CS43131 ASP_SPRATE 支持的最低三档） */
typedef enum {
    AUDIO_FS_32000 = 32000,
    AUDIO_FS_44100 = 44100,
    AUDIO_FS_48000 = 48000,
} audio_fs_t;

/** 初始化音频子系统（I2S 通道 + CS43131） */
esp_err_t audio_init(void);

/** 以指定采样率开始 PCM 播放（冲掉旧缓冲，常驻输出任务异步配置时钟并取消静音） */
esp_err_t audio_pcm_start(audio_fs_t fs);

/** 写入交织的 16bit PCM 样本（[L0,R0,L1,R1,...]），送入环形缓冲，满时背压阻塞 */
esp_err_t audio_pcm_write(const int16_t *samples, size_t frames);

/** 停止 PCM 播放（冲掉缓冲，输出任务播完在手提示音后静音休眠） */
esp_err_t audio_pcm_stop(void);

/** 合成提示音（正弦 + 可选指数衰减）：由常驻输出任务立即消费，
 *  播放中混音并 duck 音乐，暂停/切歌间隙/空闲时独播，不依赖播放任务生命周期 */
esp_err_t audio_beep(uint16_t freq_hz, uint16_t ms, bool decay);

/** 音量档位：0 = 静音，1~30 线性映射 20%~80%（人耳有效区间线性化） */
#define AUDIO_VOL_LEVEL_MUTE    0u   /* 静音档：音量寄存器写最小 0xFF */
#define AUDIO_VOL_LEVEL_MIN     1u   /* 最小非静音档（对应 20%） */
#define AUDIO_VOL_LEVEL_MAX     30u  /* 最大档（对应 80%） */
#define AUDIO_VOL_LEVEL_DEFAULT 16u  /* 默认档（NVS 无设置时，对应约 59%） */

/* 档位→百分比映射端点：1 档 = 20%，30 档 = 80%（每档约 2.07 个百分点） */
#define AUDIO_VOL_PERCENT_MIN   35u
#define AUDIO_VOL_PERCENT_MAX   85u

/** 设置音量档位（映射到 CS43131 音量寄存器） */
esp_err_t audio_set_volume_level(uint8_t level);

/** @brief 当前播放采样率 */
audio_fs_t audio_get_fs(void);

/** @brief 当前音量档位（0~30） */
uint8_t audio_get_volume_level(void);

#ifdef __cplusplus
}
#endif
